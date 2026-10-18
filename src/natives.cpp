#include "extension.h"
#include "descriptors.h"
#include "values.h"
#include "watch.h"

#include <datamap.h>
#include <server_class.h>

// ---------------------------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------------------------

static IPluginFunction *GetCallback(IPluginContext *ctx, cell_t id)
{
	IPluginFunction *fn = ctx->GetFunctionById((funcid_t)id);
	if (!fn)
		ctx->ThrowNativeError("Invalid callback function id (%x)", id);
	return fn;
}

static CBaseEntity *GetEntity(IPluginContext *ctx, cell_t ref)
{
	CBaseEntity *ent = gamehelpers->ReferenceToEntity(ref);
	if (!ent)
		ctx->ThrowNativeError("Entity %d (%d) is invalid", gamehelpers->ReferenceToIndex(ref), ref);
	return ent;
}

// callback(int domain, const char[] path, const char[] name, const char[] declaredIn, int offset,
//          int size, TEDType type, int bits, int flags, const char[] value, any data)
static void EmitDesc(IPluginFunction *fn, const PropDesc &d, const char *value, cell_t data)
{
	fn->PushCell(d.domain);
	fn->PushString(d.path.c_str());
	fn->PushString(d.name.c_str());
	fn->PushString(d.declaredIn.c_str());
	fn->PushCell(d.offset);
	fn->PushCell(d.size);
	fn->PushCell(d.type);
	fn->PushCell(d.bits);
	fn->PushCell(d.flags);
	fn->PushString(value);
	fn->PushCell(data);
	fn->Execute(nullptr);
}

// ---------------------------------------------------------------------------------------------
// introspection
// ---------------------------------------------------------------------------------------------

// void TED_ForEachNetClass(TEDNetClassCallback cb, any data = 0)
// cb(const char[] netclass, const char[] sendTable, int numLeafProps, any data)
static cell_t TED_ForEachNetClass(IPluginContext *ctx, const cell_t *params)
{
	IPluginFunction *fn = GetCallback(ctx, params[1]);
	if (!fn)
		return 0;

	cell_t count = 0;
	for (ServerClass *sc = gamedll->GetAllServerClasses(); sc; sc = sc->m_pNext)
	{
		const ClassDesc *cd = GetNetClassDesc(sc);
		fn->PushString(sc->GetName());
		fn->PushString(sc->m_pTable ? sc->m_pTable->GetName() : "");
		fn->PushCell(cd ? (cell_t)cd->props.size() : 0);
		fn->PushCell(params[2]);
		fn->Execute(nullptr);
		count++;
	}
	return count;
}

// int TED_DescribeNetClass(const char[] netclass, TEDDescCallback cb, any data = 0)
static cell_t TED_DescribeNetClass(IPluginContext *ctx, const cell_t *params)
{
	char *name;
	ctx->LocalToString(params[1], &name);
	IPluginFunction *fn = GetCallback(ctx, params[2]);
	if (!fn)
		return 0;

	const ClassDesc *cd = GetNetClassDesc(name);
	if (!cd)
		return -1;

	for (const PropDesc &d : cd->props)
		EmitDesc(fn, d, "", params[3]);
	return (cell_t)cd->props.size();
}

// int TED_Describe(int entity, int domains, TEDDescCallback cb, any data = 0)
// Same callback, but `value` carries the entity's current value.
static cell_t TED_Describe(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	IPluginFunction *fn = GetCallback(ctx, params[3]);
	if (!ent || !fn)
		return 0;

	const int objectId = gamehelpers->ReferenceToIndex(params[1]);
	cell_t total = 0;
	uint8_t buf[kStringShadowSize];
	char text[512];

	for (int domain : {(int)TEDDomain_Net, (int)TEDDomain_Data, (int)TEDDomain_Conn})
	{
		if (!(params[2] & domain))
			continue;
		const ClassDesc *cd = domain == TEDDomain_Net  ? GetNetDescForEntity(ent)
		                    : domain == TEDDomain_Data ? GetDataDescForEntity(ent)
		                                               : GetConnDescForEntity(ent);
		if (!cd)
			continue;
		for (const PropDesc &d : cd->props)
		{
			ReadProp(d, ent, objectId, buf);
			FormatValue(d, buf, text, sizeof(text));
			EmitDesc(fn, d, text, params[4]);
			total++;
		}
	}
	return total;
}

// bool TED_GetEntityClasses(int entity, char[] netclass, int ncLen, char[] datamap, int dmLen)
static cell_t TED_GetEntityClasses(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	if (!ent)
		return 0;

	ServerClass *sc = gamehelpers->FindEntityServerClass(ent);
	datamap_t *map = gamehelpers->GetDataMap(ent);
	ctx->StringToLocal(params[2], params[3], sc ? sc->GetName() : "");
	ctx->StringToLocal(params[4], params[5], map && map->dataClassName ? map->dataClassName : "");
	return 1;
}

// bool TED_SetValue(int entity, TEDDomain domain, const char[] path, const char[] value,
//                   char[] error, int errLen)
static cell_t TED_SetValue(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	if (!ent)
		return 0;

	char *path, *value;
	ctx->LocalToString(params[3], &path);
	ctx->LocalToString(params[4], &value);

	auto fail = [&](const char *msg) -> cell_t
	{
		ctx->StringToLocal(params[5], params[6], msg);
		return 0;
	};

	const ClassDesc *cd = params[2] == TEDDomain_Net ? GetNetDescForEntity(ent)
	                    : params[2] == TEDDomain_Data ? GetDataDescForEntity(ent) : nullptr;
	if (!cd)
		return fail("unknown domain or entity has no such descriptor table");

	const PropDesc *match = nullptr;
	int matches = 0;
	for (const PropDesc &d : cd->props)
	{
		if (d.path == path) { match = &d; matches = 1; break; }   // exact path wins
		if (d.name == path) { match = &d; matches++; }            // leaf name must be unambiguous
	}
	if (!match)
		return fail("property not found");
	if (matches > 1)
		return fail("leaf name is ambiguous, use the full path");

	uint8_t buf[kStringShadowSize];
	char error[128];
	if (!ParseValue(*match, value, buf, error, sizeof(error)))
		return fail(error);

	memcpy((uint8_t *)ent + match->offset, buf, match->size);

	if (match->domain == TEDDomain_Net)
	{
		if (edict_t *edict = gamehelpers->EdictOfIndex(gamehelpers->ReferenceToIndex(params[1])))
			gamehelpers->SetEdictStateChanged(edict, match->offset);
	}
	return 1;
}

// ---------------------------------------------------------------------------------------------
// watching
// ---------------------------------------------------------------------------------------------

// int TED_Watch(int entity, int domains, int owner = 0)
static cell_t TED_Watch(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	return ent ? Watch_Create(ent, params[2], params[3]) : 0;
}

static cell_t TED_Unwatch(IPluginContext *ctx, const cell_t *params)       { return Watch_Remove(params[1]); }
static cell_t TED_UnwatchOwner(IPluginContext *ctx, const cell_t *params)  { return Watch_RemoveOwner(params[1]); }

// void TED_SetPaused(int watch, bool paused)   -- watch 0 = every watch
static cell_t TED_SetPaused(IPluginContext *ctx, const cell_t *params)
{
	Watch_SetPaused(params[1], params[2] != 0);
	return 0;
}

// void TED_ForEachWatch(TEDWatchCallback cb, any data = 0, int owner = -1)
// cb(int watch, int owner, int entity, int domains, bool alive, bool paused,
//    const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data)
static cell_t TED_ForEachWatch(IPluginContext *ctx, const cell_t *params)
{
	IPluginFunction *fn = GetCallback(ctx, params[1]);
	if (!fn)
		return 0;

	cell_t count = 0;
	for (int id : Watch_Ids(params[3]))   // copy: callbacks may remove watches
	{
		Watch *w = Watch_Find(id);
		if (!w)
			continue;
		fn->PushCell(w->id);
		fn->PushCell(w->owner);
		fn->PushCell(w->entIndex);
		fn->PushCell(w->domains);
		fn->PushCell(w->alive);
		fn->PushCell(w->paused);
		fn->PushString(w->classname.c_str());
		fn->PushString(w->netclass.c_str());
		fn->PushString(w->datamap.c_str());
		fn->PushCell((cell_t)w->props.size());
		fn->PushCell(params[2]);
		fn->Execute(nullptr);
		count++;
	}
	return count;
}

// bool TED_SetMute(int watch, const char[] pattern, bool mute)
static cell_t TED_SetMute(IPluginContext *ctx, const cell_t *params)
{
	char *pattern;
	ctx->LocalToString(params[2], &pattern);
	return Watch_SetMute(params[1], pattern, params[3] != 0);
}

static cell_t TED_ClearMutes(IPluginContext *ctx, const cell_t *params)
{
	Watch_ClearMutes(params[1]);
	return 0;
}

// void TED_Noise(int watch, float minRatio, TEDNoiseCallback cb, any data = 0)
// cb(int domain, const char[] path, int changes, int ticksChanged, int ticksObserved, any data)
static cell_t TED_Noise(IPluginContext *ctx, const cell_t *params)
{
	Watch *w = Watch_Find(params[1]);
	IPluginFunction *fn = GetCallback(ctx, params[3]);
	if (!w || !fn)
		return 0;

	const float minRatio = sp_ctof(params[2]);
	cell_t count = 0;
	for (const TrackedProp &tp : w->props)
	{
		if (!w->ticksObserved || tp.ticksChanged == 0)
			continue;
		if ((float)tp.ticksChanged / (float)w->ticksObserved < minRatio)
			continue;
		fn->PushCell(tp.desc->domain);
		fn->PushString(tp.desc->path.c_str());
		fn->PushCell((cell_t)tp.changes);
		fn->PushCell((cell_t)tp.ticksChanged);
		fn->PushCell((cell_t)w->ticksObserved);
		fn->PushCell(params[4]);
		fn->Execute(nullptr);
		count++;
	}
	return count;
}

// void TED_ResetStats(int watch)   -- 0 = every watch
static cell_t TED_ResetStats(IPluginContext *ctx, const cell_t *params)
{
	Watch_ResetStats(params[1]);
	return 0;
}

static cell_t TED_Snapshot(IPluginContext *ctx, const cell_t *params) { return Watch_Snapshot(params[1]); }
static cell_t TED_Diff(IPluginContext *ctx, const cell_t *params)     { return Watch_Diff(params[1]); }

// void TED_Sample(const char[] label)
static cell_t TED_Sample(IPluginContext *ctx, const cell_t *params)
{
	char *label;
	ctx->LocalToString(params[1], &label);
	Watch_Sample(Phase_Register(label));
	return 0;
}

// void TED_SetPhaseMask(int mask)
static cell_t TED_SetPhaseMask(IPluginContext *ctx, const cell_t *params)
{
	Phase_SetMask((unsigned)params[1]);
	return 0;
}

const sp_nativeinfo_t g_TEDNativeList[] =
{
	{"TED_ForEachNetClass",   TED_ForEachNetClass},
	{"TED_DescribeNetClass",  TED_DescribeNetClass},
	{"TED_Describe",          TED_Describe},
	{"TED_GetEntityClasses",  TED_GetEntityClasses},
	{"TED_SetValue",          TED_SetValue},
	{"TED_Watch",             TED_Watch},
	{"TED_Unwatch",           TED_Unwatch},
	{"TED_UnwatchOwner",      TED_UnwatchOwner},
	{"TED_SetPaused",         TED_SetPaused},
	{"TED_ForEachWatch",      TED_ForEachWatch},
	{"TED_SetMute",           TED_SetMute},
	{"TED_ClearMutes",        TED_ClearMutes},
	{"TED_Noise",             TED_Noise},
	{"TED_ResetStats",        TED_ResetStats},
	{"TED_Snapshot",          TED_Snapshot},
	{"TED_Diff",              TED_Diff},
	{"TED_Sample",            TED_Sample},
	{"TED_SetPhaseMask",      TED_SetPhaseMask},
	{nullptr,                 nullptr},
};
