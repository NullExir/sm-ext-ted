// tEntDev - UI plugin for the tentdev extension.
//
// Hub menu (sm_ted), a visible watch set, console/chat/file output with coalescing of spammy
// properties, noise-based mute suggestions, and an optional EMS HUD status summary (L4D2).
//
// Netprops (Prop_Send), datamap fields (Prop_Data) and network classes are never mixed:
// every line carries a tag and the channels can be toggled independently:
//   [NET]   netprop changes            (extension, tick sampled)
//   [DATA]  datamap field changes      (extension, tick sampled)
//   [CONN]  output connection changes  (extension, tick sampled: AddOutput / DeleteOutput / OnlyOnce)
//   [OUT]   outputs firing             (SDKTools output hook)
//   [IN]    inputs received            (DHooks on CBaseEntity::AcceptInput)
// Dumps: netprops + datamaps (show), keyvalues (keys), inputs, outputs and their connections.
#pragma semicolon 1
#pragma newdecls required

#include <sourcemod>
#include <sdktools>
#include <sdkhooks>
#include <tentdev>
#tryinclude <l4d2_ems_hud>   // optional: without it the EMS HUD summary is left out

#include <dhooks>

#define PLUGIN_VERSION   "2.1.0"

#define MAX_PATTERN      128
#define HUD_SLOTS        4
#define HUD_TEXT_MAX     128          // EMS slot buffer: 127 characters + terminator

#define KIND_ENTITY      0            // one specific entity
#define KIND_NETCLASS    1            // every entity of a network class, including future ones
#define KIND_CLASSNAME   2            // every entity with a classname, including future ones

#define SINK_CONSOLE     0
#define SINK_CHAT        1
#define SINK_FILE        2

// Channels: what a client wants to see. The first three are tEntDev watch domains (TEDDomain_*),
// the last two are events captured by this plugin.
#define CH_NET           TEDDomain_Net
#define CH_DATA          TEDDomain_Data
#define CH_CONN          TEDDomain_Conn
#define CH_OUT           8
#define CH_IN            16
#define CH_EXT           TEDDomain_All          // sampled by the extension
#define CH_ALL           31
#define CHANNEL_COUNT    5

#define MAX_ENTITIES     4096
#define LINE_LEN         512

// variant_t (the value of an input) as passed by value to AcceptInput: 12 byte union, 4 byte
// entity handle, 4 byte field type.
#define VARIANT_SIZE           20
#define VARIANT_ENTITY_OFFSET  12
#define VARIANT_TYPE_OFFSET    16
#define PARAM_VARIANT          4        // AcceptInput(name, activator, caller, variant, outputID)

enum struct Target
{
	int  kind;
	char key[64];     // KIND_ENTITY: classname at selection time, otherwise the class name
	int  ref;         // KIND_ENTITY: entity reference
}

// A property that changed repeatedly inside one coalescing window.
enum struct Pending
{
	float start;
	int   owner;
	int   watch;
	int   entity;
	int   domain;
	int   suppressed;
	int   tick;
	char  path[96];
	char  last[64];
	char  phase[24];
}

// Index 0 is the server console.
ArrayList g_Targets[MAXPLAYERS + 1];
ArrayList g_Mutes[MAXPLAYERS + 1];
ArrayList g_Suggest[MAXPLAYERS + 1];
int       g_Channels[MAXPLAYERS + 1];
ArrayList g_IoRefs[MAXPLAYERS + 1];     // entrefs a client watches with the OUT or IN channel on
int       g_DumpRef[MAXPLAYERS + 1];    // entity of the open dump menu
int       g_Sink[MAXPLAYERS + 1];
bool      g_Paused[MAXPLAYERS + 1];
bool      g_PickByClassname[MAXPLAYERS + 1];
char      g_PickKey[MAXPLAYERS + 1][64];

StringMap g_Pending;
bool      g_AnyRules;

ConVar g_cvCoalesce;
ConVar g_cvNoiseRatio;
ConVar g_cvPostThink;
ConVar g_cvHud;
ConVar g_cvHudSlots;

bool g_IsL4D2;
int  g_HudSlot[HUD_SLOTS];
bool g_HudOwned[HUD_SLOTS];
bool g_HudWarned[HUD_SLOTS];
char g_HudLast[HUD_SLOTS][HUD_TEXT_MAX];
bool g_HudEnabledMap;
int  g_HudTotal;
char g_HudLines[3][HUD_TEXT_MAX];

// Scratch state for enumeration callbacks (SourcePawn callbacks carry a single `any`).
int  g_ScratchKind;
char g_ScratchKey[64];
int  g_ScratchCount;
int  g_ScratchEntity;

char g_TypeNames[][] = { "int", "float", "vector", "vector2d", "quat", "string", "bool", "color", "ehandle", "ptr", "raw", "connections" };
char g_SinkNames[][] = { "console", "chat", "file" };
char g_ChannelNames[][] = { "NET", "DATA", "CONN", "OUT", "IN" };
char g_ChannelHelp[][] = { "netprop changes", "datamap field changes", "output connection changes", "outputs firing", "inputs received" };

// g_io: output / input capture. Hooks are attached once per watched entity and stay until it dies
// (SDKTools and DHooks remove them with the entity); who gets to see an event is decided per client
// from g_IoRefs and g_Channels, see RouteIo().
enum struct IoTrace
{
	DynamicHook inputHook;
	int         ref[MAX_ENTITIES];    // entref of the entities that already carry the hooks

	void Reset()
	{
		for (int i = 0; i < MAX_ENTITIES; i++)
			this.ref[i] = 0;
	}

	void Forget(int entity)
	{
		if (entity > 0 && entity < MAX_ENTITIES)
			this.ref[entity] = 0;
	}

	bool InputsAvailable()
	{
		return this.inputHook != null;
	}

	// AcceptInput is a virtual: its vtable offset comes from the SDKTools gamedata.
	void Setup()
	{
		this.Reset();
		this.inputHook = null;

		GameData data = new GameData("sdktools.games");
		int offset = -1;
		if (data != null)
		{
			offset = data.GetOffset("AcceptInput");
			delete data;
		}

		if (offset < 0)
		{
			LogMessage("Input monitoring disabled: no AcceptInput offset in sdktools.games gamedata");
			return;
		}

		this.inputHook = new DynamicHook(offset, HookType_Entity, ReturnType_Bool, ThisPointer_CBaseEntity);
		this.inputHook.AddParam(HookParamType_CharPtr);
		this.inputHook.AddParam(HookParamType_CBaseEntity);
		this.inputHook.AddParam(HookParamType_CBaseEntity);
		this.inputHook.AddParam(HookParamType_Object, VARIANT_SIZE, DHookPass_ByVal | DHookPass_ODTOR | DHookPass_OCTOR | DHookPass_OASSIGNOP);
		this.inputHook.AddParam(HookParamType_Int);
	}

	void Attach(int entity)
	{
		if (entity <= 0 || entity >= MAX_ENTITIES)
			return;

		int entref = EntIndexToEntRef(entity);
		if (this.ref[entity] == entref)
			return;

		this.ref[entity] = entref;

		if (this.inputHook != null)
			this.inputHook.HookEntity(Hook_Pre, entity, Hook_AcceptInput);

		TED_DescribeOutputs(entity, CB_HookOutput, entity);
	}
}

IoTrace g_io;

public Plugin myinfo =
{
	name        = "tEntDev",
	author      = "Thrawn, NullExir",
	description = "Entity netprop / datamap / netclass watcher UI",
	version     = PLUGIN_VERSION,
	url         = "github.com/NullExir/sm-ext-ted"
};

// =============================================================================================
// Lifecycle
// =============================================================================================

public void OnPluginStart()
{
	g_IsL4D2 = (GetEngineVersion() == Engine_Left4Dead2);

	g_cvCoalesce   = CreateConVar("sm_ted_coalesce", "1.0", "Window in seconds in which repeated changes of one property collapse into a summary line (0 = off)", _, true, 0.0);
	g_cvNoiseRatio = CreateConVar("sm_ted_noise_ratio", "0.5", "A property that changes on at least this fraction of ticks counts as noise", _, true, 0.0, true, 1.0);
	g_cvPostThink  = CreateConVar("sm_ted_postthink", "1", "Add a PostThink sample point per player (finer change attribution)", _, true, 0.0, true, 1.0);
	g_cvHud        = CreateConVar("sm_ted_hud", "0", "Show a server-wide watch summary on the L4D2 EMS HUD (enables challenge mode HUD)", _, true, 0.0, true, 1.0);
	g_cvHudSlots   = CreateConVar("sm_ted_hud_slots", "0,1,7,8", "Four EMS HUD slot ids used for the summary, comma separated");
	g_cvHud.AddChangeHook(OnHudCvarChanged);
	g_cvHudSlots.AddChangeHook(OnHudCvarChanged);

	RegAdminCmd("sm_ted", Cmd_Ted, ADMFLAG_ROOT, "tEntDev hub. See sm_ted help");

	g_Pending = new StringMap();
	g_io.Setup();
	for (int i = 0; i <= MAXPLAYERS; i++)
	{
		g_Channels[i] = DefaultChannels();
		g_Sink[i] = SINK_CONSOLE;
	}

	ParseHudSlots();
	CreateTimer(0.25, Timer_Coalesce, _, TIMER_REPEAT);
	CreateTimer(1.0, Timer_Hud, _, TIMER_REPEAT);

	for (int client = 1; client <= MaxClients; client++)
	{
		if (IsClientInGame(client))
			OnClientPutInServer(client);
	}

	AutoExecConfig(true, "tentdev");
}

public void OnPluginEnd()
{
	// Watches live inside the extension and would outlive this plugin.
	for (int i = 0; i <= MaxClients; i++)
		TED_UnwatchOwner(i);
	ClearHud();
}

public void OnMapStart()
{
	g_HudEnabledMap = false;
	for (int i = 0; i < HUD_SLOTS; i++)
	{
		g_HudOwned[i] = false;      // game rules were reset by the map change
		g_HudLast[i][0] = '\0';
	}

	// Old entities are gone: drop single-entity targets, re-resolve class targets shortly.
	g_io.Reset();
	for (int c = 0; c <= MaxClients; c++)
	{
		TED_UnwatchOwner(c);
		if (g_IoRefs[c] != null)
			g_IoRefs[c].Clear();
		if (g_Targets[c] == null)
			continue;
		for (int i = g_Targets[c].Length - 1; i >= 0; i--)
		{
			Target tg;
			g_Targets[c].GetArray(i, tg, sizeof(tg));
			if (tg.kind == KIND_ENTITY)
				g_Targets[c].Erase(i);
		}
	}
	RecountRules();
	CreateTimer(3.0, Timer_ResyncAll, _, TIMER_FLAG_NO_MAPCHANGE);
}

public Action Timer_ResyncAll(Handle timer)
{
	for (int c = 0; c <= MaxClients; c++)
	{
		if (g_Targets[c] != null && g_Targets[c].Length > 0)
			SyncClient(c);
	}
	return Plugin_Stop;
}

public void OnClientPutInServer(int client)
{
	SDKHook(client, SDKHook_PostThinkPost, Hook_PostThinkPost);
}

public void Hook_PostThinkPost(int client)
{
	if (g_cvPostThink.BoolValue)
		TED_Sample("PostThink");
}

public void OnClientDisconnect(int client)
{
	TED_UnwatchOwner(client);
	delete g_Targets[client];
	delete g_Mutes[client];
	delete g_Suggest[client];
	delete g_IoRefs[client];
	g_Channels[client] = DefaultChannels();
	g_Sink[client] = SINK_CONSOLE;
	g_Paused[client] = false;
	RecountRules();
}

// The input channel is only offered when the AcceptInput hook could be built.
int DefaultChannels()
{
	return g_io.InputsAvailable() ? CH_ALL : (CH_ALL & ~CH_IN);
}

public void OnEntityDestroyed(int entity)
{
	g_io.Forget(entity);
}

// =============================================================================================
// Small helpers
// =============================================================================================

ArrayList Targets(int client)
{
	if (g_Targets[client] == null)
		g_Targets[client] = new ArrayList(sizeof(Target));
	return g_Targets[client];
}

ArrayList Mutes(int client)
{
	if (g_Mutes[client] == null)
		g_Mutes[client] = new ArrayList(ByteCountToCells(MAX_PATTERN));
	return g_Mutes[client];
}

void RecountRules()
{
	g_AnyRules = false;
	for (int c = 0; c <= MaxClients && !g_AnyRules; c++)
	{
		if (g_Targets[c] == null)
			continue;
		for (int i = 0; i < g_Targets[c].Length; i++)
		{
			Target tg;
			g_Targets[c].GetArray(i, tg, sizeof(tg));
			if (tg.kind != KIND_ENTITY)
			{
				g_AnyRules = true;
				break;
			}
		}
	}
}

ArrayList IoRefs(int client)
{
	if (g_IoRefs[client] == null)
		g_IoRefs[client] = new ArrayList();
	return g_IoRefs[client];
}

// Tag of a channel (CH_*), which for the first three is also the domain of a TED_OnChange.
char[] DomainTag(int channel)
{
	char tag[8];
	switch (channel)
	{
		case CH_NET:
			strcopy(tag, sizeof(tag), "NET");
		case CH_DATA:
			strcopy(tag, sizeof(tag), "DATA");
		case CH_CONN:
			strcopy(tag, sizeof(tag), "CONN");
		case CH_OUT:
			strcopy(tag, sizeof(tag), "OUT");
		default:
			strcopy(tag, sizeof(tag), "IN");
	}
	return tag;
}

// Mute pattern prefix of a domain: net: / data: / conn:
char[] DomainPrefix(int domain)
{
	char prefix[8];
	switch (domain)
	{
		case TEDDomain_Net:
			strcopy(prefix, sizeof(prefix), "net");
		case TEDDomain_Data:
			strcopy(prefix, sizeof(prefix), "data");
		default:
			strcopy(prefix, sizeof(prefix), "conn");
	}
	return prefix;
}

void ChannelSummary(int mask, char[] buffer, int maxlen)
{
	buffer[0] = '\0';
	for (int i = 0; i < CHANNEL_COUNT; i++)
	{
		if (!(mask & (1 << i)))
			continue;

		if (buffer[0] != '\0')
			StrCat(buffer, maxlen, " ");
		StrCat(buffer, maxlen, g_ChannelNames[i]);
	}
}

// "net conn out", "both" / "props" (net + data), "io" (conn + out + in), "all". 0 = unknown word.
int ParseChannels(int args, int first)
{
	int mask = 0;
	char word[16];
	for (int i = first; i <= args; i++)
	{
		GetCmdArg(i, word, sizeof(word));
		if (StrEqual(word, "net"))
			mask |= CH_NET;
		else if (StrEqual(word, "data"))
			mask |= CH_DATA;
		else if (StrEqual(word, "conn"))
			mask |= CH_CONN;
		else if (StrEqual(word, "out"))
			mask |= CH_OUT;
		else if (StrEqual(word, "in"))
			mask |= CH_IN;
		else if (StrEqual(word, "both") || StrEqual(word, "props"))
			mask |= CH_NET | CH_DATA;
		else if (StrEqual(word, "io"))
			mask |= CH_CONN | CH_OUT | CH_IN;
		else if (StrEqual(word, "all"))
			mask |= CH_ALL;
		else
			return 0;
	}
	return mask;
}

void DescribeEntity(int entity, char[] buffer, int maxlen)
{
	if (entity < 0 || !IsValidEntity(entity))
	{
		Format(buffer, maxlen, "none (%d)", entity);
		return;
	}

	if (entity >= 1 && entity <= MaxClients && IsClientInGame(entity))
	{
		Format(buffer, maxlen, "#%d player %N", entity, entity);
		return;
	}

	char classname[64], targetname[64];
	GetEntityClassname(entity, classname, sizeof(classname));
	GetEntPropString(entity, Prop_Data, "m_iName", targetname, sizeof(targetname));

	if (targetname[0] == '\0')
		Format(buffer, maxlen, "#%d %s", entity, classname);
	else
		Format(buffer, maxlen, "#%d %s (%s)", entity, classname, targetname);
}

// Writes one line to wherever the owner wants their output (console, chat or file).
void Emit(int owner, const char[] line)
{
	bool live = (owner > 0 && IsClientInGame(owner));

	switch (g_Sink[owner])
	{
		case SINK_CHAT:
		{
			if (live)
			{
				PrintToChat(owner, "%s", line);
				return;
			}
		}
		case SINK_FILE:
		{
			char path[PLATFORM_MAX_PATH];
			BuildPath(Path_SM, path, sizeof(path), "logs/tentdev_%d.log", owner);
			LogToFileEx(path, "%s", line);
			return;
		}
	}

	if (live)
		PrintToConsole(owner, "%s", line);
	else
		PrintToServer("%s", line);
}

void EmitF(int owner, const char[] fmt, any ...)
{
	char buffer[1024];
	VFormat(buffer, sizeof(buffer), fmt, 3);
	Emit(owner, buffer);
}

// An explicit numeric argument (from `first` on) wins, otherwise the caller's crosshair target.
bool ResolveEntity(int client, int args, int first, int &entity)
{
	char arg[32];
	for (int i = first; i <= args; i++)
	{
		GetCmdArg(i, arg, sizeof(arg));
		int len = strlen(arg);
		int value;
		if (len > 0 && StringToIntEx(arg, value) == len)
		{
			if (!IsValidEntity(value))
			{
				ReplyToCommand(client, "[TED] Entity %d is not valid.", value);
				return false;
			}
			entity = value;
			return true;
		}
	}

	if (client == 0)
	{
		ReplyToCommand(client, "[TED] From the server console, pass an entity index.");
		return false;
	}

	entity = GetClientAimTarget(client, false);   // -1: nothing, -2: unsupported
	if (entity < 0)
	{
		ReplyToCommand(client, "[TED] You are not aiming at an entity. Pass an entity index instead.");
		return false;
	}
	return true;
}

// =============================================================================================
// Targets and watches
// =============================================================================================

public void CB_CollectEntity(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data)
{
	view_as<ArrayList>(data).Push(entity);
}

public void CB_CollectWatch(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data)
{
	view_as<ArrayList>(data).Push(watch);
}

ArrayList CollectWatches(int client)
{
	ArrayList ids = new ArrayList();
	TED_ForEachWatch(CB_CollectWatch, ids, client);
	return ids;
}

bool IsWatched(int client, int entity)
{
	ArrayList entities = new ArrayList();
	TED_ForEachWatch(CB_CollectEntity, entities, client);
	bool found = (entities.FindValue(entity) != -1);
	delete entities;
	return found;
}

bool MatchesTarget(int entity, const Target tg)
{
	if (!IsValidEntity(entity))
		return false;

	char name[64], datamap[64];
	if (tg.kind == KIND_NETCLASS)
	{
		TED_GetEntityClasses(entity, name, sizeof(name), datamap, sizeof(datamap));
		return StrEqual(name, tg.key);
	}
	if (tg.kind == KIND_CLASSNAME)
	{
		if (!GetEntityClassname(entity, name, sizeof(name)))
			return false;
		return StrEqual(name, tg.key);
	}
	return EntRefToEntIndex(tg.ref) == entity;
}

int AddWatch(int client, int entity)
{
	if (IsWatched(client, entity))
		return 0;

	// A channel set without extension domains still creates a (property-less) watch: it owns the
	// entity for the OUT / IN hooks and reports when the entity is gone.
	int id = TED_Watch(entity, g_Channels[client] & CH_EXT, client);
	if (id == 0)
		return 0;

	if (g_Mutes[client] != null)
	{
		char pattern[MAX_PATTERN];
		for (int i = 0; i < g_Mutes[client].Length; i++)
		{
			g_Mutes[client].GetString(i, pattern, sizeof(pattern));
			TED_SetMute(id, pattern, true);
		}
	}
	if (g_Paused[client])
		TED_SetPaused(id, true);

	if (g_Channels[client] & (CH_OUT | CH_IN))
	{
		g_io.Attach(entity);
		IoRefs(client).Push(EntIndexToEntRef(entity));
	}
	return id;
}

void AttachTarget(int client, const Target tg)
{
	if (tg.kind == KIND_ENTITY)
	{
		int entity = EntRefToEntIndex(tg.ref);
		if (entity != INVALID_ENT_REFERENCE)
			AddWatch(client, entity);
		return;
	}

	for (int entity = 0; entity < GetMaxEntities(); entity++)
	{
		if (MatchesTarget(entity, tg))
			AddWatch(client, entity);
	}
}

// Rebuilds every watch of a client from its target list (domain change, map change ...).
void SyncClient(int client)
{
	TED_UnwatchOwner(client);
	if (g_IoRefs[client] != null)
		g_IoRefs[client].Clear();
	if (g_Targets[client] == null)
		return;

	for (int i = 0; i < g_Targets[client].Length; i++)
	{
		Target tg;
		g_Targets[client].GetArray(i, tg, sizeof(tg));
		AttachTarget(client, tg);
	}
}

bool AddEntityTarget(int client, int entity)
{
	int ref = EntIndexToEntRef(entity);
	ArrayList list = Targets(client);
	for (int i = 0; i < list.Length; i++)
	{
		Target existing;
		list.GetArray(i, existing, sizeof(existing));
		if (existing.kind == KIND_ENTITY && existing.ref == ref)
			return false;
	}

	Target tg;
	tg.kind = KIND_ENTITY;
	tg.ref = ref;
	GetEntityClassname(entity, tg.key, sizeof(tg.key));
	list.PushArray(tg, sizeof(tg));
	AttachTarget(client, tg);
	return true;
}

bool AddClassTarget(int client, int kind, const char[] key)
{
	ArrayList list = Targets(client);
	for (int i = 0; i < list.Length; i++)
	{
		Target existing;
		list.GetArray(i, existing, sizeof(existing));
		if (existing.kind == kind && StrEqual(existing.key, key))
			return false;
	}

	Target tg;
	tg.kind = kind;
	strcopy(tg.key, sizeof(tg.key), key);
	list.PushArray(tg, sizeof(tg));
	AttachTarget(client, tg);
	RecountRules();
	return true;
}

void RemoveTarget(int client, int index)
{
	ArrayList list = Targets(client);
	if (index < 0 || index >= list.Length)
		return;
	list.Erase(index);
	SyncClient(client);
	RecountRules();
}

void ClearTargets(int client)
{
	Targets(client).Clear();
	TED_UnwatchOwner(client);
	if (g_IoRefs[client] != null)
		g_IoRefs[client].Clear();
	RecountRules();
}

// New entities that match a class target get watched once their classes are resolvable.
public void OnEntityCreated(int entity, const char[] classname)
{
	if (g_AnyRules && entity > 0)
		RequestFrame(Frame_AttachNew, EntIndexToEntRef(entity));
}

public void Frame_AttachNew(any ref)
{
	int entity = EntRefToEntIndex(ref);
	if (entity == INVALID_ENT_REFERENCE)
		return;

	for (int c = 0; c <= MaxClients; c++)
	{
		if (g_Targets[c] == null)
			continue;
		for (int i = 0; i < g_Targets[c].Length; i++)
		{
			Target tg;
			g_Targets[c].GetArray(i, tg, sizeof(tg));
			if (tg.kind != KIND_ENTITY && MatchesTarget(entity, tg))
				AddWatch(c, entity);
		}
	}
}

public void TED_OnWatchEnded(int watch, int owner, int entityRef, const char[] classname)
{
	if (g_IoRefs[owner] != null)
	{
		int slot = g_IoRefs[owner].FindValue(entityRef);
		if (slot != -1)
			g_IoRefs[owner].Erase(slot);
	}

	// Class targets just lose the dead entity; single-entity targets stay listed as gone.
	bool explicitTarget = false;
	if (g_Targets[owner] != null)
	{
		for (int i = 0; i < g_Targets[owner].Length; i++)
		{
			Target tg;
			g_Targets[owner].GetArray(i, tg, sizeof(tg));
			if (tg.kind == KIND_ENTITY && tg.ref == entityRef)
				explicitTarget = true;
		}
	}

	if (explicitTarget)
		EmitF(owner, "[TED] watch #%d ended: %s no longer exists", watch, classname);
	else
		TED_Unwatch(watch);
}

// =============================================================================================
// Mutes and noise
// =============================================================================================

bool HasMute(int client, const char[] pattern)
{
	return g_Mutes[client] != null && g_Mutes[client].FindString(pattern) != -1;
}

bool AddMute(int client, const char[] pattern)
{
	if (HasMute(client, pattern))
		return false;

	Mutes(client).PushString(pattern);
	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_SetMute(ids.Get(i), pattern, true);
	delete ids;
	return true;
}

bool RemoveMute(int client, const char[] pattern)
{
	if (!HasMute(client, pattern))
		return false;

	g_Mutes[client].Erase(g_Mutes[client].FindString(pattern));
	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_SetMute(ids.Get(i), pattern, false);
	delete ids;
	return true;
}

void ClearMutes(int client)
{
	if (g_Mutes[client] != null)
		g_Mutes[client].Clear();

	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_ClearMutes(ids.Get(i));
	delete ids;
}

// Loads patterns from addons/sourcemod/configs/tentdev/<name>.cfg, one glob per line.
int LoadMuteFile(int client, const char[] name)
{
	for (int i = 0; name[i] != '\0'; i++)
	{
		if (!IsCharAlpha(name[i]) && !IsCharNumeric(name[i]) && name[i] != '_' && name[i] != '-')
			return -1;
	}

	char path[PLATFORM_MAX_PATH];
	BuildPath(Path_SM, path, sizeof(path), "configs/tentdev/%s.cfg", name);
	File file = OpenFile(path, "r");
	if (file == null)
		return -1;

	int added = 0;
	char line[MAX_PATTERN];
	while (file.ReadLine(line, sizeof(line)))
	{
		TrimString(line);
		if (line[0] == '\0' || line[0] == ';' || line[0] == '#' || strncmp(line, "//", 2) == 0)
			continue;
		if (AddMute(client, line))
			added++;
	}
	delete file;
	return added;
}

public void CB_Noise(int domain, const char[] path, int changes, int ticksChanged, int ticksObserved, any client)
{
	char pattern[MAX_PATTERN];
	Format(pattern, sizeof(pattern), "%s:%s", DomainPrefix(domain), path);

	if (HasMute(client, pattern) || g_Suggest[client].FindString(pattern) != -1)
		return;
	g_Suggest[client].PushString(pattern);
}

void CollectNoise(int client)
{
	delete g_Suggest[client];
	g_Suggest[client] = new ArrayList(ByteCountToCells(MAX_PATTERN));

	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_Noise(ids.Get(i), g_cvNoiseRatio.FloatValue, CB_Noise, client);
	delete ids;
}

void ShowSuggestions(int client)
{
	CollectNoise(client);
	int n = g_Suggest[client].Length;

	if (n == 0)
	{
		ReplyToCommand(client, "[TED] Nothing noisy right now (>= %.0f%% of ticks).", g_cvNoiseRatio.FloatValue * 100.0);
		return;
	}

	if (client == 0)
	{
		char pattern[MAX_PATTERN];
		for (int i = 0; i < n; i++)
		{
			g_Suggest[client].GetString(i, pattern, sizeof(pattern));
			PrintToServer("  %s", pattern);
		}
		PrintToServer("[TED] %d noisy properties. Mute with: sm_ted mute <pattern>", n);
		return;
	}

	Menu menu = new Menu(Menu_Suggest);
	menu.SetTitle("Noisy properties (%d)\nSelect to mute", n);
	menu.AddItem("*all", "Mute all");
	char pattern[MAX_PATTERN];
	for (int i = 0; i < n; i++)
	{
		g_Suggest[client].GetString(i, pattern, sizeof(pattern));
		menu.AddItem(pattern, pattern);
	}
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

void StartLearn(int client, float seconds)
{
	ArrayList ids = CollectWatches(client);
	if (ids.Length == 0)
	{
		ReplyToCommand(client, "[TED] No watches. Add a target first.");
		delete ids;
		return;
	}
	for (int i = 0; i < ids.Length; i++)
		TED_ResetStats(ids.Get(i));
	delete ids;

	ReplyToCommand(client, "[TED] Observing for %.0f s... do whatever makes the entity noisy.", seconds);
	CreateTimer(seconds, Timer_Learn, client > 0 ? GetClientUserId(client) : 0, TIMER_FLAG_NO_MAPCHANGE);
}

public Action Timer_Learn(Handle timer, any userid)
{
	int client = userid > 0 ? GetClientOfUserId(userid) : 0;
	if (userid > 0 && client == 0)
		return Plugin_Stop;
	ShowSuggestions(client);
	return Plugin_Stop;
}

// =============================================================================================
// Output (events from the extension)
// =============================================================================================

public void TED_OnChange(int watch, int owner, int tick, const char[] phase, int entity, int domain, const char[] path, const char[] name, const char[] oldValue, const char[] newValue, int offset, int count)
{
	if (!Coalesce(owner, watch, entity, domain, path, newValue, phase, tick))
		return;

	EmitF(owner, "[tick %d] [%s] #%d ent %d %s: %s -> %s  (%s)", tick, DomainTag(domain), watch, entity, path, oldValue, newValue, phase);

	// The line only says that the list changed: show what it is now.
	if (domain == TEDDomain_Conn && IsValidEntity(entity))
		TED_DescribeConnections(entity, path, CB_ConnLine, owner);
}

// True when the event is to be printed now. False when it was folded into the summary of an
// earlier event of the same property inside the coalescing window. `watch` only has to be unique
// per source: property events pass their watch id, I/O events the entity index.
bool Coalesce(int owner, int watch, int entity, int domain, const char[] path, const char[] last, const char[] phase, int tick)
{
	float window = g_cvCoalesce.FloatValue;
	if (window <= 0.0)
		return true;

	char key[160];
	Format(key, sizeof(key), "%d:%d:%d:%s", owner, watch, domain, path);

	Pending p;
	float now = GetEngineTime();
	bool had = g_Pending.GetArray(key, p, sizeof(p));
	if (had && now - p.start < window)
	{
		// Already printed the first change of this window: just remember the latest.
		p.suppressed++;
		p.tick = tick;
		strcopy(p.last, sizeof(p.last), last);
		strcopy(p.phase, sizeof(p.phase), phase);
		g_Pending.SetArray(key, p, sizeof(p));
		return false;
	}

	// The previous window ended before the flush timer got to it: don't lose its summary.
	if (had && p.suppressed > 0)
		EmitSummary(p);

	p.start = now;
	p.owner = owner;
	p.watch = watch;
	p.entity = entity;
	p.domain = domain;
	p.suppressed = 0;
	p.tick = tick;
	strcopy(p.path, sizeof(p.path), path);
	strcopy(p.last, sizeof(p.last), last);
	strcopy(p.phase, sizeof(p.phase), phase);
	g_Pending.SetArray(key, p, sizeof(p));
	return true;
}

void EmitSummary(const Pending p)
{
	if (p.domain & CH_EXT)
		EmitF(p.owner, "[tick %d] [%s] #%d ent %d %s: +%d more changes (last %s)  (%s)", p.tick, DomainTag(p.domain), p.watch, p.entity, p.path, p.suppressed, p.last, p.phase);
	else
		EmitF(p.owner, "[tick %d] [%s] ent %d %s: +%d more (last %s)  (%s)", p.tick, DomainTag(p.domain), p.entity, p.path, p.suppressed, p.last, p.phase);
}

public void CB_ConnLine(int index, const char[] target, const char[] input, const char[] parameter, float delay, int timesToFire, int id, any client)
{
	EmitF(client, "    [%d] %s,%s,%s,%.2f,%d  (id %d)", index, target, input, parameter, delay, timesToFire, id);
}

public Action Timer_Coalesce(Handle timer)
{
	float window = g_cvCoalesce.FloatValue;
	float now = GetEngineTime();

	StringMapSnapshot snap = g_Pending.Snapshot();
	char key[160];
	for (int i = 0; i < snap.Length; i++)
	{
		snap.GetKey(i, key, sizeof(key));

		Pending p;
		if (!g_Pending.GetArray(key, p, sizeof(p)))
			continue;
		if (now - p.start < window)
			continue;

		if (p.suppressed > 0)
			EmitSummary(p);
		g_Pending.Remove(key);
	}
	delete snap;
	return Plugin_Continue;
}

// =============================================================================================
// EMS HUD (server-wide: GameRules props are shared by every player)
// =============================================================================================

#if defined _l4d2_ems_hud_included

void ParseHudSlots()
{
	ClearHud();

	char value[64], parts[HUD_SLOTS][8];
	g_cvHudSlots.GetString(value, sizeof(value));
	int n = ExplodeString(value, ",", parts, HUD_SLOTS, sizeof(parts[]));

	for (int i = 0; i < HUD_SLOTS; i++)
	{
		g_HudSlot[i] = -1;
		g_HudWarned[i] = false;
		if (i < n)
		{
			int slot = StringToInt(parts[i]);
			if (slot >= 0 && slot < MAX_SIZE_HUD)
				g_HudSlot[i] = slot;
		}
	}
}

public void OnHudCvarChanged(ConVar convar, const char[] oldValue, const char[] newValue)
{
	ParseHudSlots();
}

void ClearHud()
{
	if (!g_IsL4D2)
		return;
	for (int i = 0; i < HUD_SLOTS; i++)
	{
		if (g_HudOwned[i] && g_HudSlot[i] >= 0)
			RemoveHUD(g_HudSlot[i]);
		g_HudOwned[i] = false;
		g_HudLast[i][0] = '\0';
	}
}

void HudSet(int i, const char[] text)
{
	int slot = g_HudSlot[i];
	if (slot < 0 || StrEqual(text, g_HudLast[i]))
		return;

	if (text[0] == '\0')
	{
		if (g_HudOwned[i])
		{
			RemoveHUD(slot);
			g_HudOwned[i] = false;
		}
		g_HudLast[i][0] = '\0';
		return;
	}

	if (!g_HudOwned[i])
	{
		if (HUDSlotIsUsed(slot))
		{
			if (!g_HudWarned[i])
			{
				g_HudWarned[i] = true;
				LogMessage("EMS HUD slot %d is already used by something else, pick another in sm_ted_hud_slots", slot);
			}
			return;
		}
		if (!g_HudEnabledMap)
		{
			EnableHUD();
			g_HudEnabledMap = true;
		}
		// Stack the four lines in the top left corner.
		HUDPlace(slot, 0.01, 0.02 + 0.045 * i, 0.7, 0.04);
		g_HudOwned[i] = true;
	}

	HUDSetLayout(slot, HUD_FLAG_TEXT | HUD_FLAG_ALIGN_LEFT | HUD_FLAG_NOBG, "%s", text);
	strcopy(g_HudLast[i], HUD_TEXT_MAX, text);
}

public void CB_HudWatch(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data)
{
	g_HudTotal++;
	if (g_HudTotal > 3)
		return;

	char who[16] = "console";
	if (owner > 0 && IsClientInGame(owner))
		GetClientName(owner, who, sizeof(who));

	Format(g_HudLines[g_HudTotal - 1], HUD_TEXT_MAX, "#%d %s: %s ent %d%s%s", watch, who, netclass, entity, alive ? "" : " GONE", paused ? " PAUSED" : "");
}

public Action Timer_Hud(Handle timer)
{
	if (!g_IsL4D2 || !g_cvHud.BoolValue)
	{
		ClearHud();
		return Plugin_Continue;
	}

	g_HudTotal = 0;
	TED_ForEachWatch(CB_HudWatch);

	char line[HUD_TEXT_MAX];
	if (g_HudTotal == 0)
	{
		for (int i = 0; i < HUD_SLOTS; i++)
			HudSet(i, "");
		return Plugin_Continue;
	}

	int muted = 0;
	bool paused = false;
	for (int c = 0; c <= MaxClients; c++)
	{
		if (g_Mutes[c] != null)
			muted += g_Mutes[c].Length;
		paused = paused || g_Paused[c];
	}

	Format(line, sizeof(line), "TED: %d watch%s | %d muted | %s", g_HudTotal, g_HudTotal == 1 ? "" : "es", muted, paused ? "paused" : "live");
	HudSet(0, line);

	for (int i = 1; i < HUD_SLOTS; i++)
	{
		int idx = i - 1;
		line[0] = '\0';
		if (g_HudTotal <= 3)
		{
			if (idx < g_HudTotal)
				strcopy(line, sizeof(line), g_HudLines[idx]);
		}
		else if (idx < 2)
		{
			strcopy(line, sizeof(line), g_HudLines[idx]);
		}
		else
		{
			Format(line, sizeof(line), "... +%d more watches", g_HudTotal - 2);
		}
		HudSet(i, line);
	}
	return Plugin_Continue;
}

#else

void ParseHudSlots() {}
void ClearHud() {}
public void OnHudCvarChanged(ConVar convar, const char[] oldValue, const char[] newValue) {}
public Action Timer_Hud(Handle timer) { return Plugin_Stop; }
#pragma unused g_HudWarned
#pragma unused g_HudEnabledMap
#pragma unused g_HudTotal
#pragma unused g_HudLines
#pragma unused g_HudSlot
#pragma unused g_HudOwned
#pragma unused g_HudLast

#endif

// =============================================================================================
// Input / output capture (channels OUT and IN)
// =============================================================================================

// A client sees I/O events of an entity it watches while the channel is on and it is not paused.
bool IoOwner(int client, int channel, int entref)
{
	return g_IoRefs[client] != null && !g_Paused[client] && (g_Channels[client] & channel) != 0 && g_IoRefs[client].FindValue(entref) != -1;
}

bool AnyIoOwner(int channel, int entref)
{
	for (int c = 0; c <= MaxClients; c++)
	{
		if (IoOwner(c, channel, entref))
			return true;
	}
	return false;
}

// Case-insensitive glob, * and ?. Same rules as the extension's property mutes.
bool GlobMatch(const char[] pattern, const char[] text)
{
	int p = 0;
	int t = 0;
	int star = -1;
	int resume = 0;

	while (text[t] != '\0')
	{
		if (pattern[p] == '*')
		{
			star = p++;
			resume = t;
		}
		else if (pattern[p] == '?' || CharToLower(pattern[p]) == CharToLower(text[t]))
		{
			p++;
			t++;
		}
		else if (star != -1)
		{
			p = star + 1;
			t = ++resume;
		}
		else
		{
			return false;
		}
	}

	while (pattern[p] == '*')
		p++;

	return pattern[p] == '\0';
}

// Length of the channel prefix to skip, or -1 when the pattern is for another channel.
// No prefix = every channel.
int MutePrefixLength(const char[] pattern, int channel)
{
	if (strncmp(pattern, "net:", 4, false) == 0)
		return channel == CH_NET ? 4 : -1;
	if (strncmp(pattern, "data:", 5, false) == 0)
		return channel == CH_DATA ? 5 : -1;
	if (strncmp(pattern, "conn:", 5, false) == 0)
		return channel == CH_CONN ? 5 : -1;
	if (strncmp(pattern, "out:", 4, false) == 0)
		return channel == CH_OUT ? 4 : -1;
	if (strncmp(pattern, "in:", 3, false) == 0)
		return channel == CH_IN ? 3 : -1;
	return 0;
}

bool IsIoMuted(int client, int channel, const char[] name)
{
	if (g_Mutes[client] == null)
		return false;

	char pattern[MAX_PATTERN];
	for (int i = 0; i < g_Mutes[client].Length; i++)
	{
		g_Mutes[client].GetString(i, pattern, sizeof(pattern));
		int skip = MutePrefixLength(pattern, channel);
		if (skip >= 0 && GlobMatch(pattern[skip], name))
			return true;
	}
	return false;
}

// Prints one event to every client that wants it. `detail` is what a coalesced summary shows as
// "last", `line` the full text.
void RouteIo(int channel, int entity, int entref, const char[] name, const char[] detail, const char[] line, int tick)
{
	for (int c = 0; c <= MaxClients; c++)
	{
		if (!IoOwner(c, channel, entref) || IsIoMuted(c, channel, name))
			continue;

		if (Coalesce(c, entity, entity, channel, name, detail, channel == CH_IN ? "Input" : "Output", tick))
			Emit(c, line);
	}
}

void CB_HookOutput(const char[] name, const char[] member, const char[] declaredIn, const char[] valueType, int connections, const char[] value, any entity)
{
	HookSingleEntityOutput(entity, name, OnOutputFired);
}

void OnOutputFired(const char[] output, int caller, int activator, float delay)
{
	if (caller <= 0)
		return;

	int entref = EntIndexToEntRef(caller);
	if (!AnyIoOwner(CH_OUT, entref))
		return;

	char who[128], by[128], detail[64], line[LINE_LEN];
	int tick = GetGameTickCount();
	DescribeEntity(caller, who, sizeof(who));
	DescribeEntity(activator, by, sizeof(by));
	Format(detail, sizeof(detail), "activator %s", by);
	Format(line, sizeof(line), "[tick %d] [OUT] %s fired %s  activator=%s delay=%.2f", tick, who, output, by, delay);
	RouteIo(CH_OUT, caller, entref, output, detail, line, tick);
}

// Reads the variant_t parameter of AcceptInput as text. Field type numbers are engine specific,
// the extension translates them.
void ReadVariant(DHookParam params, char[] buffer, int maxlen)
{
	buffer[0] = '\0';
	int fieldType = params.GetObjectVar(PARAM_VARIANT, VARIANT_TYPE_OFFSET, ObjectValueType_Int);

	switch (TED_GetFieldTypeKind(fieldType))
	{
		case TEDValue_None:
		{
		}
		case TEDValue_Int:
		{
			Format(buffer, maxlen, "%d", params.GetObjectVar(PARAM_VARIANT, 0, ObjectValueType_Int));
		}
		case TEDValue_Bool:
		{
			Format(buffer, maxlen, "%d", params.GetObjectVar(PARAM_VARIANT, 0, ObjectValueType_Bool) ? 1 : 0);
		}
		case TEDValue_Float:
		{
			float value = params.GetObjectVar(PARAM_VARIANT, 0, ObjectValueType_Float);
			Format(buffer, maxlen, "%.3f", value);
		}
		case TEDValue_String:
		{
			// A string_t is a pointer: never dereference a null one.
			if (params.GetObjectVar(PARAM_VARIANT, 0, ObjectValueType_Int) != 0)
				params.GetObjectVarString(PARAM_VARIANT, 0, ObjectValueType_CharPtr, buffer, maxlen);
		}
		case TEDValue_Vector:
		{
			float vec[3];
			params.GetObjectVarVector(PARAM_VARIANT, 0, ObjectValueType_Vector, vec);
			Format(buffer, maxlen, "%.2f %.2f %.2f", vec[0], vec[1], vec[2]);
		}
		case TEDValue_Color:
		{
			int rgba = params.GetObjectVar(PARAM_VARIANT, 0, ObjectValueType_Int);
			Format(buffer, maxlen, "%d %d %d %d", rgba & 0xFF, (rgba >> 8) & 0xFF, (rgba >> 16) & 0xFF, (rgba >> 24) & 0xFF);
		}
		case TEDValue_Entity:
		{
			int target = params.GetObjectVar(PARAM_VARIANT, VARIANT_ENTITY_OFFSET, ObjectValueType_Ehandle);
			if (target > 0 && IsValidEntity(target))
				Format(buffer, maxlen, "#%d", target);
			else
				strcopy(buffer, maxlen, "none");
		}
		default:
		{
			strcopy(buffer, maxlen, "(unsupported type)");
		}
	}
}

// bool CBaseEntity::AcceptInput(const char *input, CBaseEntity *activator, CBaseEntity *caller,
//                               variant_t value, int outputID)
// Pre hook that only reads: the input always goes through.
MRESReturn Hook_AcceptInput(int entity, DHookReturn hReturn, DHookParam hParams)
{
	int entref = EntIndexToEntRef(entity);
	if (!AnyIoOwner(CH_IN, entref))
		return MRES_Ignored;

	char input[64], value[128], who[128], by[128], from[128], detail[64], line[LINE_LEN];
	hParams.GetString(1, input, sizeof(input));
	int activator = hParams.IsNull(2) ? -1 : hParams.Get(2);
	int caller = hParams.IsNull(3) ? -1 : hParams.Get(3);
	int outputId = hParams.Get(5);
	ReadVariant(hParams, value, sizeof(value));

	int tick = GetGameTickCount();
	DescribeEntity(entity, who, sizeof(who));
	DescribeEntity(activator, by, sizeof(by));
	DescribeEntity(caller, from, sizeof(from));
	Format(detail, sizeof(detail), "param \"%s\"", value);
	Format(line, sizeof(line), "[tick %d] [IN] %s <- %s  param=\"%s\" activator=%s caller=%s", tick, who, input, value, by, from);

	// An input fired by an output carries the id of the connection that triggered it.
	if (outputId > 0)
	{
		char via[48];
		Format(via, sizeof(via), "  (connection id %d)", outputId);
		StrCat(line, sizeof(line), via);
	}

	RouteIo(CH_IN, entity, entref, input, detail, line, tick);
	return MRES_Ignored;
}

// =============================================================================================
// Dumps
// =============================================================================================

public void CB_Desc(int domain, const char[] path, const char[] name, const char[] declaredIn, int offset, int size, TEDType type, int bits, int flags, const char[] value, any client)
{
	char extra[24];
	if (bits > 0)
		Format(extra, sizeof(extra), ", %d bits", bits);

	if (value[0] != '\0')
		EmitF(client, "[%s] %s = %s  (+%d, %s%s, in %s)", DomainTag(domain), path, value, offset, g_TypeNames[view_as<int>(type)], extra, declaredIn);
	else
		EmitF(client, "[%s] %s  (+%d, %d B, %s%s, in %s)", DomainTag(domain), path, offset, size, g_TypeNames[view_as<int>(type)], extra, declaredIn);
}

public void CB_Key(const char[] key, const char[] member, const char[] declaredIn, TEDType type, int offset, const char[] value, any client)
{
	EmitF(client, "[KEY] %s = %s  (%s, +%d, %s, in %s)", key, value, member, offset, g_TypeNames[view_as<int>(type)], declaredIn);
}

public void CB_Input(const char[] name, const char[] member, const char[] declaredIn, const char[] paramType, any client)
{
	EmitF(client, "[INPUT] %s  (param %s, %s, in %s)", name, paramType, member, declaredIn);
}

public void CB_Output(const char[] name, const char[] member, const char[] declaredIn, const char[] valueType, int connections, const char[] value, any client)
{
	if (value[0] != '\0')
		EmitF(client, "[OUTPUT] %s  (%d connection%s, last value %s %s, %s, in %s)", name, connections, connections == 1 ? "" : "s", valueType, value, member, declaredIn);
	else
		EmitF(client, "[OUTPUT] %s  (%d connection%s, %s, in %s)", name, connections, connections == 1 ? "" : "s", member, declaredIn);

	if (connections > 0)
		TED_DescribeConnections(g_ScratchEntity, name, CB_ConnLine, client);
}

void DumpIdentity(int client, int entity)
{
	char desc[192], netclass[64], datamap[64], model[PLATFORM_MAX_PATH];
	DescribeEntity(entity, desc, sizeof(desc));
	TED_GetEntityClasses(entity, netclass, sizeof(netclass), datamap, sizeof(datamap));

	EmitF(client, "=== Entity %s ===", desc);
	EmitF(client, "  index=%d  ref=%d  netclass=%s  datamap=%s", entity, EntIndexToEntRef(entity), netclass, datamap);

	if (HasEntProp(entity, Prop_Data, "m_ModelName"))
	{
		GetEntPropString(entity, Prop_Data, "m_ModelName", model, sizeof(model));
		if (model[0] != '\0')
			EmitF(client, "  model=%s", model);
	}
}

void DumpKeys(int client, int entity)
{
	EmitF(client, "--- keyvalues ---");
	int n = TED_DescribeKeys(entity, CB_Key, client);
	EmitF(client, "%d keyvalues", n);
}

void DumpInputs(int client, int entity)
{
	EmitF(client, "--- inputs ---");
	int n = TED_DescribeInputs(entity, CB_Input, client);
	EmitF(client, "%d inputs", n);
}

void DumpOutputs(int client, int entity)
{
	EmitF(client, "--- outputs and connections (target,input,parameter,delay,times to fire) ---");
	g_ScratchEntity = entity;
	int n = TED_DescribeOutputs(entity, CB_Output, client);
	EmitF(client, "%d outputs", n);
}

void DumpProps(int client, int entity)
{
	EmitF(client, "--- properties ---");
	int n = TED_Describe(entity, TEDDomain_All, CB_Desc, client);
	EmitF(client, "%d properties", n);
}

void DumpEverything(int client, int entity)
{
	DumpIdentity(client, entity);
	DumpProps(client, entity);
	DumpKeys(client, entity);
	DumpInputs(client, entity);
	DumpOutputs(client, entity);
}

public void CB_ClassCount(const char[] netclass, const char[] sendTable, int numProps, any data)
{
	// Counts are filled in below; this only prints the static part.
	EmitF(view_as<int>(data), "%s (%s) %d netprops", netclass, sendTable, numProps);
}

public void CB_ListWatch(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any client)
{
	EmitF(client, "  watch #%d ent %d %s  net:%s data:%s  %d props %s%s", watch, entity, classname, netclass, datamap, numProps, alive ? "" : "[gone] ", paused ? "[paused]" : "");
}

public void CB_CountMatching(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data)
{
	if (g_ScratchKind == KIND_NETCLASS && StrEqual(netclass, g_ScratchKey))
		g_ScratchCount++;
	else if (g_ScratchKind == KIND_CLASSNAME && StrEqual(classname, g_ScratchKey))
		g_ScratchCount++;
}

void DescribeTarget(const Target tg, char[] buffer, int maxlen, int client)
{
	switch (tg.kind)
	{
		case KIND_ENTITY:
		{
			int entity = EntRefToEntIndex(tg.ref);
			if (entity == INVALID_ENT_REFERENCE)
				Format(buffer, maxlen, "%s [gone]", tg.key);
			else
				Format(buffer, maxlen, "ent %d %s", entity, tg.key);
		}
		default:
		{
			g_ScratchKind = tg.kind;
			strcopy(g_ScratchKey, sizeof(g_ScratchKey), tg.key);
			g_ScratchCount = 0;
			TED_ForEachWatch(CB_CountMatching, 0, client);
			Format(buffer, maxlen, "%s %s (%d live)", tg.kind == KIND_NETCLASS ? "netclass" : "classname", tg.key, g_ScratchCount);
		}
	}
}

void PrintStatus(int client)
{
	char text[128];
	ChannelSummary(g_Channels[client], text, sizeof(text));
	EmitF(client, "[TED] channels: %s | output: %s | %s | %d muted%s",
		text,
		g_SinkNames[g_Sink[client]],
		g_Paused[client] ? "paused" : "live",
		g_Mutes[client] != null ? g_Mutes[client].Length : 0,
		g_io.InputsAvailable() ? "" : " | IN unavailable (no AcceptInput offset)");

	ArrayList list = Targets(client);
	if (list.Length == 0)
		Emit(client, "[TED] no targets. Use: sm_ted watch [entity] | watchclass <netclass> | watchname <classname>");

	for (int i = 0; i < list.Length; i++)
	{
		Target tg;
		list.GetArray(i, tg, sizeof(tg));
		DescribeTarget(tg, text, sizeof(text), client);
		EmitF(client, "[TED] target %d: %s", i + 1, text);
	}
	TED_ForEachWatch(CB_ListWatch, client, client);
}

void ListClasses(int client, bool byClassname)
{
	StringMap counts = new StringMap();
	ArrayList names = new ArrayList(ByteCountToCells(64));
	char name[64], datamap[64];

	for (int entity = 0; entity < GetMaxEntities(); entity++)
	{
		if (!IsValidEntity(entity))
			continue;

		if (byClassname)
		{
			if (!GetEntityClassname(entity, name, sizeof(name)))
				continue;
		}
		else
		{
			TED_GetEntityClasses(entity, name, sizeof(name), datamap, sizeof(datamap));
		}
		if (name[0] == '\0')
			continue;

		int n;
		if (!counts.GetValue(name, n))
		{
			names.PushString(name);
			n = 0;
		}
		counts.SetValue(name, n + 1);
	}

	names.Sort(Sort_Ascending, Sort_String);
	for (int i = 0; i < names.Length; i++)
	{
		int n;
		names.GetString(i, name, sizeof(name));
		counts.GetValue(name, n);
		EmitF(client, "%s x%d", name, n);
	}
	delete names;
	delete counts;
}

// =============================================================================================
// Commands
// =============================================================================================

void ShowHelp(int client)
{
	ReplyToCommand(client, "[TED] sm_ted                          hub menu (in game)");
	ReplyToCommand(client, "[TED] sm_ted status                   targets, watches, settings");
	ReplyToCommand(client, "[TED] sm_ted watch [entity]           watch an entity (default: aim)");
	ReplyToCommand(client, "[TED] sm_ted watchclass <netclass>    watch every entity of a network class");
	ReplyToCommand(client, "[TED] sm_ted watchname <classname>    watch every entity with a classname");
	ReplyToCommand(client, "[TED] sm_ted unwatch <n|all>          remove target n (see status)");
	ReplyToCommand(client, "[TED] sm_ted show [net|data|conn|all] [entity]   dump properties and values");
	ReplyToCommand(client, "[TED] sm_ted keys|inputs|outputs [entity]   dump keyvalues / inputs / outputs with connections");
	ReplyToCommand(client, "[TED] sm_ted dump [entity]            everything about an entity");
	ReplyToCommand(client, "[TED] sm_ted outdel <entity> <output> <n|all>   delete output connection(s)");
	ReplyToCommand(client, "[TED] sm_ted class [netclass]         list live network classes / dump one class");
	ReplyToCommand(client, "[TED] sm_ted names                    list live classnames");
	ReplyToCommand(client, "[TED] sm_ted channels <net data conn out in | props io all>   what to watch (alias: domains)");
	ReplyToCommand(client, "[TED] sm_ted mute|unmute <glob>       e.g. net:m_vecOrigin* in:SetHealth out:OnUser*  (prefix optional)");
	ReplyToCommand(client, "[TED] sm_ted mutes | clearmutes | mutefile <name>");
	ReplyToCommand(client, "[TED] sm_ted learn [seconds]          find noisy properties and offer to mute them");
	ReplyToCommand(client, "[TED] sm_ted out console|chat|file    where change lines go");
	ReplyToCommand(client, "[TED] sm_ted pause | resume | snap | diff");
	ReplyToCommand(client, "[TED] sm_ted set <entity> <net|data> <path> <value>");
	ReplyToCommand(client, "[TED] sm_ted hud on|off");
}

public Action Cmd_Ted(int client, int args)
{
	if (args == 0)
	{
		if (client == 0)
			PrintStatus(client);
		else
			ShowHub(client);
		return Plugin_Handled;
	}

	char sub[24], arg[MAX_PATTERN];
	GetCmdArg(1, sub, sizeof(sub));
	if (args >= 2)
		GetCmdArg(2, arg, sizeof(arg));

	if (StrEqual(sub, "status") || StrEqual(sub, "list"))
	{
		PrintStatus(client);
	}
	else if (StrEqual(sub, "watch"))
	{
		int entity;
		if (!ResolveEntity(client, args, 2, entity))
			return Plugin_Handled;
		if (AddEntityTarget(client, entity))
			ReplyToCommand(client, "[TED] Watching entity %d.", entity);
		else
			ReplyToCommand(client, "[TED] Entity %d is already a target.", entity);
	}
	else if (StrEqual(sub, "watchclass") || StrEqual(sub, "watchname"))
	{
		if (args < 2)
		{
			ReplyToCommand(client, "[TED] Usage: sm_ted %s <%s>", sub, StrEqual(sub, "watchclass") ? "netclass" : "classname");
			return Plugin_Handled;
		}
		int kind = StrEqual(sub, "watchclass") ? KIND_NETCLASS : KIND_CLASSNAME;
		if (AddClassTarget(client, kind, arg))
			ReplyToCommand(client, "[TED] Watching every %s (new ones are picked up automatically).", arg);
		else
			ReplyToCommand(client, "[TED] %s is already a target.", arg);
	}
	else if (StrEqual(sub, "unwatch"))
	{
		if (StrEqual(arg, "all"))
		{
			ClearTargets(client);
			ReplyToCommand(client, "[TED] All targets removed.");
		}
		else if (args >= 2 && StringToInt(arg) > 0)
		{
			RemoveTarget(client, StringToInt(arg) - 1);
			ReplyToCommand(client, "[TED] Target removed.");
		}
		else
		{
			ReplyToCommand(client, "[TED] Usage: sm_ted unwatch <n|all>");
		}
	}
	else if (StrEqual(sub, "show"))
	{
		int domains = g_Channels[client] & CH_EXT;
		if (StrEqual(arg, "net"))
			domains = TEDDomain_Net;
		else if (StrEqual(arg, "data"))
			domains = TEDDomain_Data;
		else if (StrEqual(arg, "conn"))
			domains = TEDDomain_Conn;
		else if (StrEqual(arg, "both"))
			domains = TEDDomain_Both;
		else if (StrEqual(arg, "all"))
			domains = TEDDomain_All;

		int entity;
		if (!ResolveEntity(client, args, 2, entity))
			return Plugin_Handled;
		int n = TED_Describe(entity, domains, CB_Desc, client);
		ReplyToCommand(client, "[TED] %d properties.", n);
	}
	else if (StrEqual(sub, "keys") || StrEqual(sub, "inputs") || StrEqual(sub, "outputs") || StrEqual(sub, "dump"))
	{
		int entity;
		if (!ResolveEntity(client, args, 2, entity))
			return Plugin_Handled;

		if (StrEqual(sub, "keys"))
			DumpKeys(client, entity);
		else if (StrEqual(sub, "inputs"))
			DumpInputs(client, entity);
		else if (StrEqual(sub, "outputs"))
			DumpOutputs(client, entity);
		else
			DumpEverything(client, entity);
	}
	else if (StrEqual(sub, "outdel"))
	{
		if (args < 4)
		{
			ReplyToCommand(client, "[TED] Usage: sm_ted outdel <entity> <output> <n|all>");
			return Plugin_Handled;
		}

		char output[64], which[16];
		GetCmdArg(3, output, sizeof(output));
		GetCmdArg(4, which, sizeof(which));
		int entity = StringToInt(arg);
		if (!IsValidEntity(entity))
		{
			ReplyToCommand(client, "[TED] Entity %d is not valid.", entity);
			return Plugin_Handled;
		}

		int result;
		if (StrEqual(which, "all"))
			result = TED_ClearConnections(entity, output);
		else
			result = TED_DeleteConnection(entity, output, StringToInt(which));

		if (result < 0)
			ReplyToCommand(client, "[TED] Entity %d has no output '%s'.", entity, output);
		else
			ReplyToCommand(client, "[TED] Deleted %d connection(s) of %s.", result, output);
	}
	else if (StrEqual(sub, "class"))
	{
		if (args < 2)
		{
			ListClasses(client, false);
		}
		else if (TED_DescribeNetClass(arg, CB_Desc, client) < 0)
		{
			ReplyToCommand(client, "[TED] Unknown network class '%s'.", arg);
		}
	}
	else if (StrEqual(sub, "names"))
	{
		ListClasses(client, true);
	}
	else if (StrEqual(sub, "channels") || StrEqual(sub, "domains"))
	{
		int mask = ParseChannels(args, 2);
		if (mask == 0)
		{
			ReplyToCommand(client, "[TED] Usage: sm_ted channels <net data conn out in | props io all>");
			return Plugin_Handled;
		}

		if ((mask & CH_IN) && !g_io.InputsAvailable())
		{
			ReplyToCommand(client, "[TED] Input monitoring is unavailable (no AcceptInput offset), IN left out.");
			mask &= ~CH_IN;
			if (mask == 0)
				return Plugin_Handled;
		}

		g_Channels[client] = mask;
		SyncClient(client);
		ChannelSummary(mask, arg, sizeof(arg));
		ReplyToCommand(client, "[TED] Channels: %s.", arg);
	}
	else if (StrEqual(sub, "mute"))
	{
		if (args < 2) { ReplyToCommand(client, "[TED] Usage: sm_ted mute <glob>"); return Plugin_Handled; }
		ReplyToCommand(client, AddMute(client, arg) ? "[TED] Muted %s" : "[TED] %s was already muted", arg);
	}
	else if (StrEqual(sub, "unmute"))
	{
		if (args < 2) { ReplyToCommand(client, "[TED] Usage: sm_ted unmute <glob>"); return Plugin_Handled; }
		ReplyToCommand(client, RemoveMute(client, arg) ? "[TED] Unmuted %s" : "[TED] %s was not muted", arg);
	}
	else if (StrEqual(sub, "mutes"))
	{
		int n = g_Mutes[client] != null ? g_Mutes[client].Length : 0;
		for (int i = 0; i < n; i++)
		{
			g_Mutes[client].GetString(i, arg, sizeof(arg));
			EmitF(client, "  %s", arg);
		}
		ReplyToCommand(client, "[TED] %d muted patterns.", n);
	}
	else if (StrEqual(sub, "clearmutes"))
	{
		ClearMutes(client);
		ReplyToCommand(client, "[TED] Mutes cleared.");
	}
	else if (StrEqual(sub, "mutefile"))
	{
		int added = args >= 2 ? LoadMuteFile(client, arg) : -1;
		if (added < 0)
			ReplyToCommand(client, "[TED] Usage: sm_ted mutefile <name>  (reads configs/tentdev/<name>.cfg)");
		else
			ReplyToCommand(client, "[TED] Muted %d patterns from %s.cfg", added, arg);
	}
	else if (StrEqual(sub, "learn"))
	{
		float seconds = args >= 2 ? StringToFloat(arg) : 3.0;
		StartLearn(client, seconds < 1.0 ? 1.0 : seconds);
	}
	else if (StrEqual(sub, "noise"))
	{
		ShowSuggestions(client);
	}
	else if (StrEqual(sub, "out"))
	{
		if (StrEqual(arg, "console"))
			g_Sink[client] = SINK_CONSOLE;
		else if (StrEqual(arg, "chat"))
			g_Sink[client] = SINK_CHAT;
		else if (StrEqual(arg, "file"))
			g_Sink[client] = SINK_FILE;
		else
		{
			ReplyToCommand(client, "[TED] Usage: sm_ted out console|chat|file");
			return Plugin_Handled;
		}
		ReplyToCommand(client, "[TED] Output: %s", arg);
	}
	else if (StrEqual(sub, "pause") || StrEqual(sub, "resume"))
	{
		SetPaused(client, StrEqual(sub, "pause"));
		ReplyToCommand(client, "[TED] %s.", g_Paused[client] ? "Paused" : "Resumed");
	}
	else if (StrEqual(sub, "snap") || StrEqual(sub, "diff"))
	{
		bool snap = StrEqual(sub, "snap");
		ArrayList ids = CollectWatches(client);
		int ok = 0;
		for (int i = 0; i < ids.Length; i++)
			ok += (snap ? TED_Snapshot(ids.Get(i)) : TED_Diff(ids.Get(i))) ? 1 : 0;
		delete ids;
		ReplyToCommand(client, snap ? "[TED] Baseline stored for %d watches." : "[TED] Compared %d watches against their baseline.", ok);
	}
	else if (StrEqual(sub, "set"))
	{
		if (args < 5)
		{
			ReplyToCommand(client, "[TED] Usage: sm_ted set <entity> <net|data> <path> <value>");
			return Plugin_Handled;
		}
		char domainArg[8], path[96], value[96], error[96];
		GetCmdArg(3, domainArg, sizeof(domainArg));
		GetCmdArg(4, path, sizeof(path));
		GetCmdArg(5, value, sizeof(value));
		int entity = StringToInt(arg);
		if (!IsValidEntity(entity))
		{
			ReplyToCommand(client, "[TED] Entity %d is not valid.", entity);
			return Plugin_Handled;
		}
		int domain = StrEqual(domainArg, "net") ? TEDDomain_Net : TEDDomain_Data;
		if (TED_SetValue(entity, domain, path, value, error, sizeof(error)))
			ReplyToCommand(client, "[TED] %s set.", path);
		else
			ReplyToCommand(client, "[TED] Could not set %s: %s", path, error);
	}
	else if (StrEqual(sub, "hud"))
	{
		if (!g_IsL4D2)
		{
			ReplyToCommand(client, "[TED] The EMS HUD is only available on Left 4 Dead 2.");
			return Plugin_Handled;
		}
		g_cvHud.SetBool(StrEqual(arg, "on") || StrEqual(arg, "1"));
		ReplyToCommand(client, "[TED] HUD %s.", g_cvHud.BoolValue ? "on" : "off");
	}
	else
	{
		ShowHelp(client);
	}
	return Plugin_Handled;
}

void SetPaused(int client, bool paused)
{
	g_Paused[client] = paused;
	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_SetPaused(ids.Get(i), paused);
	delete ids;
}

// =============================================================================================
// Menus
// =============================================================================================

void ShowHub(int client)
{
	int targets = Targets(client).Length;
	ArrayList ids = CollectWatches(client);
	int watches = ids.Length;
	delete ids;

	Menu menu = new Menu(Menu_Hub);
	menu.SetTitle("tEntDev\n%d targets, %d watches | %s", targets, watches, g_Paused[client] ? "PAUSED" : "live");

	char text[96];
	Format(text, sizeof(text), "Targets (%d)", targets);
	menu.AddItem("targets", text);
	menu.AddItem("add", "Add target");
	char channels[48];
	ChannelSummary(g_Channels[client], channels, sizeof(channels));
	Format(text, sizeof(text), "Channels: %s", channels);
	menu.AddItem("channels", text);
	menu.AddItem("dump", "Dump entity...");
	Format(text, sizeof(text), "Filters (%d muted)", g_Mutes[client] != null ? g_Mutes[client].Length : 0);
	menu.AddItem("filters", text);
	Format(text, sizeof(text), "Output: %s", g_SinkNames[g_Sink[client]]);
	menu.AddItem("output", text);
	menu.AddItem("pause", g_Paused[client] ? "Resume watching" : "Pause watching");
	if (g_IsL4D2)
	{
		Format(text, sizeof(text), "HUD: %s", g_cvHud.BoolValue ? "on" : "off");
		menu.AddItem("hud", text);
	}
	menu.ExitButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_Hub(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[16];
		menu.GetItem(item, info, sizeof(info));

		if (StrEqual(info, "targets"))
			ShowTargets(client);
		else if (StrEqual(info, "add"))
			ShowAdd(client);
		else if (StrEqual(info, "filters"))
			ShowFilters(client);
		else if (StrEqual(info, "channels"))
			ShowChannels(client);
		else if (StrEqual(info, "dump"))
			ShowDump(client);
		else
		{
			if (StrEqual(info, "output"))
				g_Sink[client] = (g_Sink[client] + 1) % sizeof(g_SinkNames);
			else if (StrEqual(info, "pause"))
				SetPaused(client, !g_Paused[client]);
			else if (StrEqual(info, "hud"))
				g_cvHud.SetBool(!g_cvHud.BoolValue);
			ShowHub(client);
		}
	}
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

void ShowChannels(int client)
{
	Menu menu = new Menu(Menu_Channels);
	menu.SetTitle("Channels\nSelect to toggle");

	char info[8], text[64];
	for (int i = 0; i < CHANNEL_COUNT; i++)
	{
		int bit = 1 << i;
		IntToString(bit, info, sizeof(info));
		Format(text, sizeof(text), "[%s] %s  %s", (g_Channels[client] & bit) ? "x" : " ", g_ChannelNames[i], g_ChannelHelp[i]);
		menu.AddItem(info, text, (bit == CH_IN && !g_io.InputsAvailable()) ? ITEMDRAW_DISABLED : ITEMDRAW_DEFAULT);
	}
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_Channels(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[8];
		menu.GetItem(item, info, sizeof(info));

		int mask = g_Channels[client] ^ StringToInt(info);
		if (mask == 0)
		{
			PrintToChat(client, "[TED] At least one channel has to stay on.");
		}
		else
		{
			g_Channels[client] = mask;
			SyncClient(client);
		}
		ShowChannels(client);
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowHub(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

// Dumps the entity under the crosshair at the moment the menu opens.
void ShowDump(int client)
{
	int entity = GetClientAimTarget(client, false);
	if (entity < 0)
	{
		PrintToChat(client, "[TED] You are not aiming at an entity.");
		ShowHub(client);
		return;
	}

	ShowDumpMenu(client, entity);
}

void ShowDumpMenu(int client, int entity)
{
	g_DumpRef[client] = EntIndexToEntRef(entity);

	char desc[128];
	DescribeEntity(entity, desc, sizeof(desc));

	Menu menu = new Menu(Menu_Dump);
	menu.SetTitle("Dump %s\nOutput: %s", desc, g_SinkNames[g_Sink[client]]);
	menu.AddItem("all", "Everything");
	menu.AddItem("props", "Properties (net, data, connections)");
	menu.AddItem("keys", "Keyvalues");
	menu.AddItem("inputs", "Inputs");
	menu.AddItem("outputs", "Outputs and connections");
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_Dump(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		int entity = EntRefToEntIndex(g_DumpRef[client]);
		if (entity == INVALID_ENT_REFERENCE)
		{
			PrintToChat(client, "[TED] That entity no longer exists.");
			ShowHub(client);
			return 0;
		}

		char info[8];
		menu.GetItem(item, info, sizeof(info));

		if (StrEqual(info, "all"))
			DumpEverything(client, entity);
		else if (StrEqual(info, "props"))
			DumpProps(client, entity);
		else if (StrEqual(info, "keys"))
			DumpKeys(client, entity);
		else if (StrEqual(info, "inputs"))
			DumpInputs(client, entity);
		else
			DumpOutputs(client, entity);

		if (g_Sink[client] != SINK_CHAT)
			PrintToChat(client, "[TED] Dumped to %s.", g_SinkNames[g_Sink[client]]);
		ShowDumpMenu(client, entity);
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowHub(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

void ShowTargets(int client)
{
	ArrayList list = Targets(client);
	Menu menu = new Menu(Menu_Targets);
	menu.SetTitle("Targets (%d)\nSelect one to remove it", list.Length);
	menu.AddItem("*clear", "Remove all", list.Length > 0 ? ITEMDRAW_DEFAULT : ITEMDRAW_DISABLED);

	char info[8], text[128];
	for (int i = 0; i < list.Length; i++)
	{
		Target tg;
		list.GetArray(i, tg, sizeof(tg));
		DescribeTarget(tg, text, sizeof(text), client);
		IntToString(i, info, sizeof(info));
		menu.AddItem(info, text);
	}
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_Targets(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[8];
		menu.GetItem(item, info, sizeof(info));
		if (StrEqual(info, "*clear"))
			ClearTargets(client);
		else
			RemoveTarget(client, StringToInt(info));
		ShowTargets(client);
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowHub(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

void ShowAdd(int client)
{
	Menu menu = new Menu(Menu_Add);
	menu.SetTitle("Add target");
	menu.AddItem("aim", "Entity I am aiming at");
	menu.AddItem("self", "Myself");
	menu.AddItem("netclass", "Pick by network class...");
	menu.AddItem("classname", "Pick by classname...");
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_Add(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[16];
		menu.GetItem(item, info, sizeof(info));

		if (StrEqual(info, "aim"))
		{
			int entity = GetClientAimTarget(client, false);
			if (entity < 0)
				PrintToChat(client, "[TED] You are not aiming at an entity.");
			else
				AddEntityTarget(client, entity);
			ShowHub(client);
		}
		else if (StrEqual(info, "self"))
		{
			AddEntityTarget(client, client);
			ShowHub(client);
		}
		else
			ShowClassPicker(client, StrEqual(info, "classname"));
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowHub(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

void ShowClassPicker(int client, bool byClassname)
{
	g_PickByClassname[client] = byClassname;

	StringMap counts = new StringMap();
	ArrayList names = new ArrayList(ByteCountToCells(64));
	char name[64], datamap[64];

	for (int entity = 0; entity < GetMaxEntities(); entity++)
	{
		if (!IsValidEntity(entity))
			continue;
		if (byClassname)
		{
			if (!GetEntityClassname(entity, name, sizeof(name)))
				continue;
		}
		else
			TED_GetEntityClasses(entity, name, sizeof(name), datamap, sizeof(datamap));
		if (name[0] == '\0')
			continue;

		int n;
		if (!counts.GetValue(name, n))
		{
			names.PushString(name);
			n = 0;
		}
		counts.SetValue(name, n + 1);
	}
	names.Sort(Sort_Ascending, Sort_String);

	Menu menu = new Menu(Menu_ClassPick);
	menu.SetTitle(byClassname ? "Classname (live count)" : "Network class (live count)");
	char text[96];
	for (int i = 0; i < names.Length; i++)
	{
		int n;
		names.GetString(i, name, sizeof(name));
		counts.GetValue(name, n);
		Format(text, sizeof(text), "%s (%d)", name, n);
		menu.AddItem(name, text);
	}
	delete names;
	delete counts;

	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_ClassPick(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		menu.GetItem(item, g_PickKey[client], sizeof(g_PickKey[]));
		ShowClassAction(client);
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowAdd(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

void ShowClassAction(int client)
{
	Menu menu = new Menu(Menu_ClassAction);
	menu.SetTitle("%s %s", g_PickByClassname[client] ? "classname" : "netclass", g_PickKey[client]);
	menu.AddItem("all", "Watch every one (new ones too)");
	menu.AddItem("one", "Watch one entity...");
	menu.AddItem("show", "Print its properties to the console");
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_ClassAction(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[8];
		menu.GetItem(item, info, sizeof(info));

		Target tg;
		tg.kind = g_PickByClassname[client] ? KIND_CLASSNAME : KIND_NETCLASS;
		strcopy(tg.key, sizeof(tg.key), g_PickKey[client]);

		if (StrEqual(info, "all"))
		{
			AddClassTarget(client, tg.kind, tg.key);
			ShowHub(client);
		}
		else if (StrEqual(info, "one"))
		{
			Menu pick = new Menu(Menu_EntityPick);
			pick.SetTitle("%s: pick an entity", tg.key);
			char idx[8], text[96], name[64];
			for (int entity = 0; entity < GetMaxEntities(); entity++)
			{
				if (!MatchesTarget(entity, tg))
					continue;
				GetEntityClassname(entity, name, sizeof(name));
				if (entity > 0 && entity <= MaxClients && IsClientInGame(entity))
					Format(text, sizeof(text), "#%d %s (%N)", entity, name, entity);
				else
					Format(text, sizeof(text), "#%d %s", entity, name);
				IntToString(entity, idx, sizeof(idx));
				pick.AddItem(idx, text);
			}
			pick.ExitBackButton = true;
			pick.Display(client, MENU_TIME_FOREVER);
		}
		else
		{
			if (!g_PickByClassname[client])
			{
				TED_DescribeNetClass(tg.key, CB_Desc, client);
			}
			else
			{
				for (int entity = 0; entity < GetMaxEntities(); entity++)
				{
					if (MatchesTarget(entity, tg))
					{
						TED_Describe(entity, g_Channels[client] & CH_EXT, CB_Desc, client);
						break;
					}
				}
			}
			PrintToChat(client, "[TED] Printed to your console.");
			ShowClassAction(client);
		}
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowClassPicker(client, g_PickByClassname[client]);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

public int Menu_EntityPick(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[8];
		menu.GetItem(item, info, sizeof(info));
		int entity = StringToInt(info);
		if (IsValidEntity(entity))
			AddEntityTarget(client, entity);
		ShowHub(client);
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowClassAction(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

void ShowFilters(int client)
{
	Menu menu = new Menu(Menu_Filters);
	int n = g_Mutes[client] != null ? g_Mutes[client].Length : 0;
	menu.SetTitle("Filters (%d muted)\nSelect a pattern to unmute it", n);
	menu.AddItem("*learn", "Find noisy properties (observe 3 s)");
	menu.AddItem("*file", "Load configs/tentdev/common.cfg");
	menu.AddItem("*clear", "Unmute everything", n > 0 ? ITEMDRAW_DEFAULT : ITEMDRAW_DISABLED);

	char pattern[MAX_PATTERN];
	for (int i = 0; i < n; i++)
	{
		g_Mutes[client].GetString(i, pattern, sizeof(pattern));
		menu.AddItem(pattern, pattern);
	}
	menu.ExitBackButton = true;
	menu.Display(client, MENU_TIME_FOREVER);
}

public int Menu_Filters(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[MAX_PATTERN];
		menu.GetItem(item, info, sizeof(info));

		if (StrEqual(info, "*learn"))
		{
			StartLearn(client, 3.0);
			ShowFilters(client);
			return 0;
		}
		else if (StrEqual(info, "*file"))
			LoadMuteFile(client, "common");
		else if (StrEqual(info, "*clear"))
			ClearMutes(client);
		else
			RemoveMute(client, info);
		ShowFilters(client);
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowHub(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}

public int Menu_Suggest(Menu menu, MenuAction action, int client, int item)
{
	if (action == MenuAction_Select)
	{
		char info[MAX_PATTERN];
		menu.GetItem(item, info, sizeof(info));

		if (StrEqual(info, "*all"))
		{
			for (int i = 0; i < g_Suggest[client].Length; i++)
			{
				g_Suggest[client].GetString(i, info, sizeof(info));
				AddMute(client, info);
			}
			ShowFilters(client);
		}
		else
		{
			AddMute(client, info);
			ShowSuggestions(client);
		}
	}
	else if (action == MenuAction_Cancel && item == MenuCancel_ExitBack)
		ShowFilters(client);
	else if (action == MenuAction_End)
		delete menu;
	return 0;
}
