#include "io.h"
#include "extension.h"
#include "descriptors.h"
#include "values.h"

#include <datamap.h>
#include <isaverestore.h>
#include <variant_t.h>

#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#ifndef TD_OFFS
	#if SOURCE_ENGINE >= SE_LEFT4DEAD
		#define TD_OFFS(td) ((td)->fieldOffset)
	#else
		#define TD_OFFS(td) ((td)->fieldOffset[TD_OFFSET_NORMAL])
	#endif
#endif

// ---------------------------------------------------------------------------------------------
// Raw layouts. Same shapes as the game's CEventAction / CBaseEntityOutput / variant_t.
// ---------------------------------------------------------------------------------------------

struct varianthax_t
{
	union
	{
		bool bVal;
		string_t iszVal;
		int iVal;
		float flVal;
		float vecVal[3];
		color32 rgbaVal;
	};
	CHandle<CBaseEntity> eVal;   // not in the union: it has a constructor

	fieldtype_t fieldType;
};

class CEventAction
{
public:
	string_t m_iTarget;        // entities to fire the input on
	string_t m_iTargetInput;   // input name
	string_t m_iParameter;     // parameter, empty if none
	float    m_flDelay;        // seconds to wait before firing
	int      m_nTimesToFire;   // -1 = always
	int      m_iIDStamp;       // unique per action

	CEventAction *m_pNext;

	// The game frees these with its own allocator.
	static void (*s_pOperatorDeleteFunc)(void *pMem);
	static void operator delete(void *pMem);
};

void (*CEventAction::s_pOperatorDeleteFunc)(void *pMem) = nullptr;

void CEventAction::operator delete(void *pMem)
{
	s_pOperatorDeleteFunc(pMem);
}

class CBaseEntityOutput
{
public:
	varianthax_t  m_Value;        // last fired value
	CEventAction *m_ActionList;

	bool DeleteElement(int index);
	int  DeleteAllElements();
};

static const int kMaxConnections = 4096;   // sanity bound against a corrupt list

bool CBaseEntityOutput::DeleteElement(int index)
{
	CEventAction *prev = nullptr;
	CEventAction *cur = m_ActionList;
	for (int i = 0; cur && i < index; i++)
	{
		prev = cur;
		cur = cur->m_pNext;
	}

	if (!cur)
		return false;

	if (prev)
		prev->m_pNext = cur->m_pNext;
	else
		m_ActionList = cur->m_pNext;

	delete cur;
	return true;
}

int CBaseEntityOutput::DeleteAllElements()
{
	int count = 0;
	CEventAction *cur = m_ActionList;
	m_ActionList = nullptr;
	while (cur)
	{
		CEventAction *next = cur->m_pNext;
		delete cur;
		cur = next;
		count++;
	}
	return count;
}

// ---------------------------------------------------------------------------------------------
// Gamedata
// ---------------------------------------------------------------------------------------------

static IGameConfig *g_pGameConf = nullptr;

void IO_Init()
{
	char error[255] = "";
	if (!gameconfs->LoadGameConfigFile("tentdev.games", &g_pGameConf, error, sizeof(error)))
	{
		smutils->LogMessage(myself, "Could not read tentdev.games.txt (%s): output connection deletion disabled", error);
		g_pGameConf = nullptr;
		return;
	}

	void *addr = nullptr;
	if (g_pGameConf->GetMemSig("CEventAction__operator_delete", &addr) && addr)
		CEventAction::s_pOperatorDeleteFunc = (void (*)(void *))addr;
	else
		smutils->LogMessage(myself, "CEventAction::operator delete not found in tentdev.games.txt: output connection deletion disabled");
}

void IO_Shutdown()
{
	CEventAction::s_pOperatorDeleteFunc = nullptr;
	if (g_pGameConf)
	{
		gameconfs->CloseGameConfigFile(g_pGameConf);
		g_pGameConf = nullptr;
	}
}

// ---------------------------------------------------------------------------------------------
// Connection summary (watch domain TEDDomain_Conn)
// ---------------------------------------------------------------------------------------------

static void HashMix(uint64_t &h, uint32_t v)
{
	h ^= v;
	h *= 1099511628211ULL;   // FNV-1a prime
}

void ReadConnections(const void *output, uint8_t *out)
{
	const CBaseEntityOutput *o = (const CBaseEntityOutput *)output;

	ConnState st;
	memset(&st, 0, sizeof(st));
	uint64_t h = 14695981039346656037ULL;

	for (const CEventAction *ev = o->m_ActionList; ev && st.count < kMaxConnections; ev = ev->m_pNext)
	{
		uint32_t delayBits;
		memcpy(&delayBits, &ev->m_flDelay, sizeof(delayBits));

		HashMix(h, (uint32_t)ev->m_iIDStamp);
		HashMix(h, (uint32_t)ev->m_nTimesToFire);
		HashMix(h, delayBits);
		st.count++;
	}

	st.hash = h;
	memcpy(out, &st, sizeof(st));
}

void FormatConnections(const uint8_t *data, char *out, size_t len)
{
	ConnState st;
	memcpy(&st, data, sizeof(st));
	snprintf(out, len, "%d connection%s #%08x", (int)st.count, st.count == 1 ? "" : "s", (unsigned)(st.hash & 0xffffffffu));
}

// ---------------------------------------------------------------------------------------------
// Field type helpers
// ---------------------------------------------------------------------------------------------

// Keep in sync with TEDValueKind in tentdev.inc
enum ValueKind
{
	ValueKind_None = 0,
	ValueKind_Int,
	ValueKind_Float,
	ValueKind_String,
	ValueKind_Vector,
	ValueKind_Entity,
	ValueKind_Color,
	ValueKind_Bool,
	ValueKind_Other,
};

static const char *FieldTypeName(int type)
{
	switch (type)
	{
	case FIELD_VOID: return "FIELD_VOID";
	case FIELD_FLOAT: return "FIELD_FLOAT";
	case FIELD_STRING: return "FIELD_STRING";
	case FIELD_VECTOR: return "FIELD_VECTOR";
	case FIELD_VECTOR2D: return "FIELD_VECTOR2D";
	case FIELD_QUATERNION: return "FIELD_QUATERNION";
	case FIELD_INTEGER: return "FIELD_INTEGER";
	case FIELD_INTEGER64: return "FIELD_INTEGER64";
	case FIELD_BOOLEAN: return "FIELD_BOOLEAN";
	case FIELD_SHORT: return "FIELD_SHORT";
	case FIELD_CHARACTER: return "FIELD_CHARACTER";
	case FIELD_COLOR32: return "FIELD_COLOR32";
	case FIELD_EMBEDDED: return "FIELD_EMBEDDED";
	case FIELD_CUSTOM: return "FIELD_CUSTOM";
	case FIELD_CLASSPTR: return "FIELD_CLASSPTR";
	case FIELD_EHANDLE: return "FIELD_EHANDLE";
	case FIELD_EDICT: return "FIELD_EDICT";
	case FIELD_POSITION_VECTOR: return "FIELD_POSITION_VECTOR";
	case FIELD_TIME: return "FIELD_TIME";
	case FIELD_TICK: return "FIELD_TICK";
	case FIELD_MODELNAME: return "FIELD_MODELNAME";
	case FIELD_SOUNDNAME: return "FIELD_SOUNDNAME";
	case FIELD_INPUT: return "FIELD_INPUT";
	case FIELD_FUNCTION: return "FIELD_FUNCTION";
	case FIELD_VMATRIX: return "FIELD_VMATRIX";
	case FIELD_VMATRIX_WORLDSPACE: return "FIELD_VMATRIX_WORLDSPACE";
	case FIELD_MATRIX3X4_WORLDSPACE: return "FIELD_MATRIX3X4_WORLDSPACE";
	case FIELD_INTERVAL: return "FIELD_INTERVAL";
	case FIELD_MODELINDEX: return "FIELD_MODELINDEX";
	case FIELD_MATERIALINDEX: return "FIELD_MATERIALINDEX";
	}
	return "FIELD_UNKNOWN";
}

static int FieldTypeKind(int type)
{
	switch (type)
	{
	case FIELD_VOID:
		return ValueKind_None;
	case FIELD_INTEGER:
	case FIELD_SHORT:
	case FIELD_CHARACTER:
	case FIELD_TICK:
	case FIELD_MODELINDEX:
	case FIELD_MATERIALINDEX:
		return ValueKind_Int;
	case FIELD_FLOAT:
	case FIELD_TIME:
		return ValueKind_Float;
	case FIELD_STRING:
	case FIELD_MODELNAME:
	case FIELD_SOUNDNAME:
		return ValueKind_String;
	case FIELD_VECTOR:
	case FIELD_POSITION_VECTOR:
		return ValueKind_Vector;
	case FIELD_EHANDLE:
	case FIELD_CLASSPTR:
		return ValueKind_Entity;
	case FIELD_COLOR32:
		return ValueKind_Color;
	case FIELD_BOOLEAN:
		return ValueKind_Bool;
	}
	return ValueKind_Other;
}

// Text of the last value an output fired with. Empty when it never carried one.
static void FormatVariant(const varianthax_t &v, char *out, size_t len)
{
	out[0] = '\0';

	switch ((int)v.fieldType)
	{
	case FIELD_FLOAT:
	case FIELD_TIME:
		snprintf(out, len, "%g", v.flVal);
		return;
	case FIELD_INTEGER:
	case FIELD_SHORT:
	case FIELD_CHARACTER:
	case FIELD_TICK:
	case FIELD_MODELINDEX:
	case FIELD_MATERIALINDEX:
		snprintf(out, len, "%d", v.iVal);
		return;
	case FIELD_BOOLEAN:
		snprintf(out, len, "%d", v.bVal ? 1 : 0);
		return;
	case FIELD_STRING:
	case FIELD_MODELNAME:
	case FIELD_SOUNDNAME:
		snprintf(out, len, "%s", v.iszVal.ToCStr());
		return;
	case FIELD_VECTOR:
	case FIELD_POSITION_VECTOR:
		snprintf(out, len, "%g %g %g", v.vecVal[0], v.vecVal[1], v.vecVal[2]);
		return;
	case FIELD_COLOR32:
	{
		const uint8_t *c = (const uint8_t *)&v.rgbaVal;
		snprintf(out, len, "%d %d %d %d", c[0], c[1], c[2], c[3]);
		return;
	}
	case FIELD_EHANDLE:
		snprintf(out, len, "%d", v.eVal.IsValid() ? v.eVal.GetEntryIndex() : -1);
		return;
	}
}

// ---------------------------------------------------------------------------------------------
// Natives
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

// An output is a FIELD_CUSTOM datamap field flagged FTYPEDESC_OUTPUT. `name` is the mapper facing
// name ("OnTrigger", case-insensitive) or the C++ member name ("m_OnTrigger").
static CBaseEntityOutput *FindOutput(CBaseEntity *ent, const char *name, const typedescription_t **ppTd = nullptr)
{
	for (datamap_t *map = gamehelpers->GetDataMap(ent); map; map = map->baseMap)
	{
		for (int i = 0; i < map->dataNumFields; i++)
		{
			const typedescription_t *td = &map->dataDesc[i];

			if (td->fieldType != FIELD_CUSTOM || !(td->flags & FTYPEDESC_OUTPUT))
				continue;

			const bool byExternal = td->externalName && strcasecmp(td->externalName, name) == 0;
			const bool byMember = td->fieldName && strcmp(td->fieldName, name) == 0;
			if (!byExternal && !byMember)
				continue;

			if (ppTd)
				*ppTd = td;
			return (CBaseEntityOutput *)((uint8_t *)ent + TD_OFFS(td));
		}
	}
	return nullptr;
}

// int TED_DescribeKeys(int entity, TEDKeyCallback cb, any data = 0)
// cb(const char[] key, const char[] member, const char[] declaredIn, TEDType type, int offset,
//    const char[] value, any data)
// Datamap fields a mapper can set (what DispatchKeyValue accepts) with their current values,
// in declaration order (base class first). Reuses the data domain descriptors.
static cell_t TED_DescribeKeys(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	IPluginFunction *fn = GetCallback(ctx, params[2]);
	if (!ent || !fn)
		return 0;

	const ClassDesc *cd = GetDataDescForEntity(ent);
	if (!cd)
		return 0;

	const int objectId = gamehelpers->ReferenceToIndex(params[1]);
	uint8_t buf[kStringShadowSize];
	char text[512];
	cell_t count = 0;

	for (const PropDesc &d : cd->props)
	{
		if (d.keyName.empty())
			continue;

		ReadProp(d, ent, objectId, buf);
		FormatValue(d, buf, text, sizeof(text));

		fn->PushString(d.keyName.c_str());
		fn->PushString(d.path.c_str());
		fn->PushString(d.declaredIn.c_str());
		fn->PushCell(d.type);
		fn->PushCell(d.offset);
		fn->PushString(text);
		fn->PushCell(params[3]);
		fn->Execute(nullptr);
		count++;
	}
	return count;
}

// int TED_DescribeInputs(int entity, TEDInputCallback cb, any data = 0)
// cb(const char[] name, const char[] member, const char[] declaredIn, const char[] paramType, any data)
// Every input the entity accepts (AcceptEntityInput), most derived class first.
// paramType is the engine field type name, "FIELD_VOID" when the input takes no parameter.
static cell_t TED_DescribeInputs(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	IPluginFunction *fn = GetCallback(ctx, params[2]);
	if (!ent || !fn)
		return 0;

	cell_t count = 0;
	for (datamap_t *map = gamehelpers->GetDataMap(ent); map; map = map->baseMap)
	{
		for (int i = 0; i < map->dataNumFields; i++)
		{
			const typedescription_t *td = &map->dataDesc[i];
			if (!(td->flags & FTYPEDESC_INPUT) || !td->externalName || td->externalName[0] == '\0')
				continue;

			fn->PushString(td->externalName);
			fn->PushString(td->fieldName ? td->fieldName : "");
			fn->PushString(map->dataClassName ? map->dataClassName : "");
			fn->PushString(FieldTypeName(td->fieldType));
			fn->PushCell(params[3]);
			fn->Execute(nullptr);
			count++;
		}
	}
	return count;
}

// int TED_DescribeOutputs(int entity, TEDOutputCallback cb, any data = 0)
// cb(const char[] name, const char[] member, const char[] declaredIn, const char[] valueType,
//    int connections, const char[] value, any data)
// Every output of the entity, most derived class first. `value` is the last value it fired with
// (empty if none), valueType its engine field type name.
static cell_t TED_DescribeOutputs(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	IPluginFunction *fn = GetCallback(ctx, params[2]);
	if (!ent || !fn)
		return 0;

	cell_t count = 0;
	char text[512];

	for (datamap_t *map = gamehelpers->GetDataMap(ent); map; map = map->baseMap)
	{
		for (int i = 0; i < map->dataNumFields; i++)
		{
			const typedescription_t *td = &map->dataDesc[i];
			if (td->fieldType != FIELD_CUSTOM || !(td->flags & FTYPEDESC_OUTPUT))
				continue;
			if (!td->externalName || td->externalName[0] == '\0')
				continue;

			const CBaseEntityOutput *out = (const CBaseEntityOutput *)((const uint8_t *)ent + TD_OFFS(td));

			int connections = 0;
			for (const CEventAction *ev = out->m_ActionList; ev && connections < kMaxConnections; ev = ev->m_pNext)
				connections++;

			FormatVariant(out->m_Value, text, sizeof(text));

			fn->PushString(td->externalName);
			fn->PushString(td->fieldName ? td->fieldName : "");
			fn->PushString(map->dataClassName ? map->dataClassName : "");
			fn->PushString(FieldTypeName((int)out->m_Value.fieldType));
			fn->PushCell(connections);
			fn->PushString(text);
			fn->PushCell(params[3]);
			fn->Execute(nullptr);
			count++;
		}
	}
	return count;
}

struct ConnCopy
{
	std::string target, input, parameter;
	float       delay;
	int         timesToFire;
	int         id;
};

// int TED_DescribeConnections(int entity, const char[] output, TEDConnectionCallback cb, any data = 0)
// cb(int index, const char[] target, const char[] input, const char[] parameter, float delay,
//    int timesToFire, int id, any data)
// Returns the number of connections, or -1 when the entity has no such output.
static cell_t TED_DescribeConnections(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	char *output;
	ctx->LocalToString(params[2], &output);
	IPluginFunction *fn = GetCallback(ctx, params[3]);
	if (!ent || !fn)
		return 0;

	CBaseEntityOutput *out = FindOutput(ent, output);
	if (!out)
		return -1;

	// Copy first: the callback is allowed to delete connections.
	std::vector<ConnCopy> list;
	for (const CEventAction *ev = out->m_ActionList; ev && (int)list.size() < kMaxConnections; ev = ev->m_pNext)
	{
		ConnCopy c;
		c.target = ev->m_iTarget.ToCStr();
		c.input = ev->m_iTargetInput.ToCStr();
		c.parameter = ev->m_iParameter.ToCStr();
		c.delay = ev->m_flDelay;
		c.timesToFire = ev->m_nTimesToFire;
		c.id = ev->m_iIDStamp;
		list.push_back(std::move(c));
	}

	for (size_t i = 0; i < list.size(); i++)
	{
		fn->PushCell((cell_t)i);
		fn->PushString(list[i].target.c_str());
		fn->PushString(list[i].input.c_str());
		fn->PushString(list[i].parameter.c_str());
		fn->PushFloat(list[i].delay);
		fn->PushCell(list[i].timesToFire);
		fn->PushCell(list[i].id);
		fn->PushCell(params[4]);
		fn->Execute(nullptr);
	}
	return (cell_t)list.size();
}

static bool CanDelete(IPluginContext *ctx)
{
	if (CEventAction::s_pOperatorDeleteFunc)
		return true;
	ctx->ThrowNativeError("Deleting connections is not available: CEventAction::operator delete missing from tentdev.games.txt");
	return false;
}

// int TED_DeleteConnection(int entity, const char[] output, int index)
// 1 = deleted, 0 = no connection at that index, -1 = entity has no such output.
static cell_t TED_DeleteConnection(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	char *output;
	ctx->LocalToString(params[2], &output);
	if (!ent || !CanDelete(ctx))
		return -1;

	CBaseEntityOutput *out = FindOutput(ent, output);
	if (!out)
		return -1;
	return out->DeleteElement(params[3]) ? 1 : 0;
}

// int TED_ClearConnections(int entity, const char[] output)
// Number of connections removed, or -1 when the entity has no such output.
static cell_t TED_ClearConnections(IPluginContext *ctx, const cell_t *params)
{
	CBaseEntity *ent = GetEntity(ctx, params[1]);
	char *output;
	ctx->LocalToString(params[2], &output);
	if (!ent || !CanDelete(ctx))
		return -1;

	CBaseEntityOutput *out = FindOutput(ent, output);
	return out ? out->DeleteAllElements() : -1;
}

// int TED_GetFieldTypeName(int fieldType, char[] name, int maxlen)
static cell_t TED_GetFieldTypeName(IPluginContext *ctx, const cell_t *params)
{
	size_t len;
	ctx->StringToLocalUTF8(params[2], params[3], FieldTypeName(params[1]), &len);
	return (cell_t)len;
}

// TEDValueKind TED_GetFieldTypeKind(int fieldType)   (also valid for variant_t field types)
static cell_t TED_GetFieldTypeKind(IPluginContext *ctx, const cell_t *params)
{
	return FieldTypeKind(params[1]);
}

const sp_nativeinfo_t g_TEDIONativeList[] =
{
	{"TED_DescribeKeys",         TED_DescribeKeys},
	{"TED_DescribeInputs",       TED_DescribeInputs},
	{"TED_DescribeOutputs",      TED_DescribeOutputs},
	{"TED_DescribeConnections",  TED_DescribeConnections},
	{"TED_DeleteConnection",     TED_DeleteConnection},
	{"TED_ClearConnections",     TED_ClearConnections},
	{"TED_GetFieldTypeName",     TED_GetFieldTypeName},
	{"TED_GetFieldTypeKind",     TED_GetFieldTypeKind},
	{nullptr,                    nullptr},
};
