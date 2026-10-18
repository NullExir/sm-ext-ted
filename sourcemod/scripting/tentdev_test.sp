// Smoke test for the tEntDev extension. Not the final UI plugin.
//
//   sm_tedx_watch [net|data|both] [entity]   watch an entity (default: the one you aim at)
//   sm_tedx_stop                             remove your watches
//   sm_tedx_list                             list your watches
//   sm_tedx_describe [entity]                dump all properties and values
//   sm_tedx_mute <glob>                      mute a property glob on all your watches
//   sm_tedx_noise                            show props changing on >= 50% of ticks
//   sm_tedx_classes                          list network classes
//   sm_tedx_io [entity]                      keyvalues, inputs, outputs and connections
//
// From the server console there is no crosshair, so pass an entity index (0 = worldspawn).
// Command output goes to whoever ran the command; change events go to whoever owns the watch.
#pragma semicolon 1
#pragma newdecls required

#include <sourcemod>
#include <sdktools>
#include <sdkhooks>
#include <tentdev>

public Plugin myinfo =
{
	name = "tEntDev - extension smoke test",
	author = "tEntDev",
	description = "Exercises the tentdev extension natives",
	version = "2.0.1",
};

public void OnPluginStart()
{
	RegAdminCmd("sm_tedx_watch", Cmd_Watch, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_stop", Cmd_Stop, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_list", Cmd_List, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_describe", Cmd_Describe, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_mute", Cmd_Mute, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_noise", Cmd_Noise, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_classes", Cmd_Classes, ADMFLAG_ROOT);
	RegAdminCmd("sm_tedx_io", Cmd_IO, ADMFLAG_ROOT);
}

public void OnClientPutInServer(int client)
{
	// Extra sample point: narrows "GameFrame.Post" down to "after this player's PostThink".
	SDKHook(client, SDKHook_PostThinkPost, Hook_PostThinkPost);
}

public void Hook_PostThinkPost(int client)
{
	TED_Sample("PostThink");
}

public void OnClientDisconnect(int client)
{
	TED_UnwatchOwner(client);
}

// Prints to a client's console, or to the server console for target 0.
// Used for anything that happens outside a command (events, callbacks); inside a command
// handler ReplyToCommand is the right tool because it follows how the command was issued.
void Out(int target, const char[] fmt, any ...)
{
	char buffer[1024];
	VFormat(buffer, sizeof(buffer), fmt, 3);

	if (target > 0 && IsClientInGame(target))
		PrintToConsole(target, "%s", buffer);
	else
		PrintToServer("%s", buffer);
}

char[] DomainName(int domain)
{
	char name[8];
	strcopy(name, sizeof(name), domain == TEDDomain_Net ? "NET" : (domain == TEDDomain_Data ? "DATA" : "CONN"));
	return name;
}

// An explicit numeric argument wins, otherwise the caller's crosshair target.
bool ResolveEntity(int client, int args, int &entity)
{
	char arg[32];
	for (int i = 1; i <= args; i++)
	{
		GetCmdArg(i, arg, sizeof(arg));
		int len = strlen(arg);
		int value;
		if (len > 0 && StringToIntEx(arg, value) == len)
		{
			if (!IsValidEntity(value))
			{
				ReplyToCommand(client, "Entity %d is not valid.", value);
				return false;
			}
			entity = value;
			return true;
		}
	}

	if (client == 0)
	{
		ReplyToCommand(client, "From the server console, pass an entity index.");
		return false;
	}

	entity = GetClientAimTarget(client, false);   // -1: nothing, -2: unsupported
	if (entity < 0)
	{
		ReplyToCommand(client, "Not aiming at an entity. Pass an entity index instead.");
		return false;
	}
	return true;
}

public Action Cmd_Watch(int client, int args)
{
	int entity;
	if (!ResolveEntity(client, args, entity))
		return Plugin_Handled;

	int domains = TEDDomain_All;
	char arg[16];
	for (int i = 1; i <= args; i++)
	{
		GetCmdArg(i, arg, sizeof(arg));
		if (StrEqual(arg, "net"))
			domains = TEDDomain_Net;
		else if (StrEqual(arg, "data"))
			domains = TEDDomain_Data;
		else if (StrEqual(arg, "conn"))
			domains = TEDDomain_Conn;
	}

	int id = TED_Watch(entity, domains, client);
	if (id)
		ReplyToCommand(client, "Watching entity %d as watch #%d", entity, id);
	else
		ReplyToCommand(client, "Could not watch entity %d", entity);
	return Plugin_Handled;
}

public Action Cmd_Stop(int client, int args)
{
	ReplyToCommand(client, "Removed %d watches", TED_UnwatchOwner(client));
	return Plugin_Handled;
}

public Action Cmd_List(int client, int args)
{
	int n = TED_ForEachWatch(OnWatch, client, client);
	ReplyToCommand(client, "%d watches", n);
	return Plugin_Handled;
}

public void OnWatch(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any client)
{
	Out(client, "#%d ent %d %s net:%s data:%s domains=%d props=%d %s%s", watch, entity, classname, netclass, datamap, domains, numProps, alive ? "" : "[gone] ", paused ? "[paused]" : "");
}

public Action Cmd_Describe(int client, int args)
{
	int entity;
	if (!ResolveEntity(client, args, entity))
		return Plugin_Handled;

	int n = TED_Describe(entity, TEDDomain_All, OnDesc, client);
	ReplyToCommand(client, "%d properties printed to console", n);
	return Plugin_Handled;
}

public void OnDesc(int domain, const char[] path, const char[] name, const char[] declaredIn, int offset, int size, TEDType type, int bits, int flags, const char[] value, any client)
{
	Out(client, "[%s] %s (+%d, %d bytes) = %s", DomainName(domain), path, offset, size, value);
}

// Collects the ids of every watch owned by `client` into an ArrayList.
ArrayList CollectWatches(int client)
{
	ArrayList ids = new ArrayList();
	TED_ForEachWatch(OnCollectWatch, ids, client);
	return ids;
}

public void OnCollectWatch(int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data)
{
	view_as<ArrayList>(data).Push(watch);
}

public Action Cmd_Mute(int client, int args)
{
	if (args < 1)
	{
		ReplyToCommand(client, "Usage: sm_tedx_mute <glob>");
		return Plugin_Handled;
	}

	char pattern[64];
	GetCmdArg(1, pattern, sizeof(pattern));

	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_SetMute(ids.Get(i), pattern, true);

	ReplyToCommand(client, "Muted '%s' on %d watches", pattern, ids.Length);
	delete ids;
	return Plugin_Handled;
}

public Action Cmd_Noise(int client, int args)
{
	ArrayList ids = CollectWatches(client);
	for (int i = 0; i < ids.Length; i++)
		TED_Noise(ids.Get(i), 0.5, OnNoise, client);
	delete ids;
	return Plugin_Handled;
}

public void OnNoise(int domain, const char[] path, int changes, int ticksChanged, int ticksObserved, any client)
{
	Out(client, "[%s] %s changed on %d/%d ticks", DomainName(domain), path, ticksChanged, ticksObserved);
}

public Action Cmd_Classes(int client, int args)
{
	int n = TED_ForEachNetClass(OnNetClass, client);
	ReplyToCommand(client, "%d network classes printed to console", n);
	return Plugin_Handled;
}

public void OnNetClass(const char[] netclass, const char[] sendTable, int numProps, any client)
{
	Out(client, "%s (%s) %d props", netclass, sendTable, numProps);
}

// Events arrive once per tick, long after the command returned, so there is no command
// context to reply to. The extension hands us the watch owner instead.
public void TED_OnChange(int watch, int owner, int tick, const char[] phase, int entity, int domain, const char[] path, const char[] name, const char[] oldValue, const char[] newValue, int offset, int count)
{
	Out(owner, "[tick %d] [%s] #%d ent %d %s: %s -> %s  (%s)", tick, DomainName(domain), watch, entity, path, oldValue, newValue, phase);
}

public void TED_OnWatchEnded(int watch, int owner, int entityRef, const char[] classname)
{
	Out(owner, "watch #%d ended (%s)", watch, classname);
}

public Action Cmd_IO(int client, int args)
{
	int entity;
	if (!ResolveEntity(client, args, entity))
		return Plugin_Handled;

	int keys = TED_DescribeKeys(entity, OnKey, client);
	int inputs = TED_DescribeInputs(entity, OnInput, client);
	int outputs = TED_DescribeOutputs(entity, OnOutput, client);
	ReplyToCommand(client, "%d keyvalues, %d inputs, %d outputs printed to console", keys, inputs, outputs);
	return Plugin_Handled;
}

public void OnKey(const char[] key, const char[] member, const char[] declaredIn, TEDType type, int offset, const char[] value, any client)
{
	Out(client, "[KEY] %s = %s (%s, +%d, in %s)", key, value, member, offset, declaredIn);
}

public void OnInput(const char[] name, const char[] member, const char[] declaredIn, const char[] paramType, any client)
{
	Out(client, "[INPUT] %s (%s, %s, in %s)", name, paramType, member, declaredIn);
}

public void OnOutput(const char[] name, const char[] member, const char[] declaredIn, const char[] valueType, int connections, const char[] value, any client)
{
	Out(client, "[OUTPUT] %s (%d connections, %s, in %s)", name, connections, member, declaredIn);
}
