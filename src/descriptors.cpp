#include "descriptors.h"
#include "extension.h"
#include "io.h"

#include <datamap.h>
#include <dt_send.h>
#include <dt_common.h>
#include <server_class.h>

#include <map>
#include <memory>
#include <string.h>

#if SOURCE_ENGINE >= SE_LEFT4DEAD
	#define TD_OFFS(td) ((td)->fieldOffset)
#else
	#define TD_OFFS(td) ((td)->fieldOffset[TD_OFFSET_NORMAL])
#endif

static std::map<std::string, std::unique_ptr<ClassDesc>> g_NetCache;
static std::map<datamap_t *, std::unique_ptr<ClassDesc>> g_DataCache;
static std::map<datamap_t *, std::unique_ptr<ClassDesc>> g_ConnCache;

static const int kMaxArrayElements = 1024;

static std::string JoinPath(const std::string &prefix, const std::string &name)
{
	return prefix.empty() ? name : prefix + "." + name;
}

// ---------------------------------------------------------------------------------------------
// Net domain
// ---------------------------------------------------------------------------------------------

static void AddNetLeaf(ClassDesc &cd, const SendProp *prop, int offset, const std::string &name,
                       const std::string &prefix, const char *tableName)
{
	PropDesc pd;
	pd.domain = TEDDomain_Net;
	pd.name = name;
	pd.path = JoinPath(prefix, name);
	pd.declaredIn = tableName ? tableName : "";
	pd.offset = offset;
	pd.bits = prop->m_nBits;
	pd.flags = prop->GetFlags();
	pd.sendProp = prop;

	switch (prop->GetType())
	{
	case DPT_Int:
	{
		int bits = prop->m_nBits;
#ifdef SPROP_VARINT
		if (prop->GetFlags() & SPROP_VARINT)
			bits = 32;
#endif
		// Same width rules SourceMod's Get/SetEntProp uses, so values match what plugins see.
		if (bits < 1 || bits >= 17)      pd.size = 4;
		else if (bits >= 9)              pd.size = 2;
		else                             pd.size = 1;

		pd.isUnsigned = (prop->GetFlags() & SPROP_UNSIGNED) != 0;
		pd.type = TEDType_Int;

		if (bits == 1)
			pd.type = TEDType_Bool;
		// Heuristic only (SendProp does not expose its proxy identity): networked EHANDLEs are
		// 21 bit unsigned ints named m_h*.
		else if (bits == NUM_NETWORKED_EHANDLE_BITS && pd.isUnsigned && name.compare(0, 3, "m_h") == 0)
		{
			pd.type = TEDType_EHandle;
			pd.size = 4;
		}
		break;
	}
	case DPT_Float:
		pd.type = TEDType_Float;
		pd.size = 4;
		break;
	case DPT_Vector:
		pd.type = TEDType_Vector;
		pd.size = 12;
		break;
	case DPT_VectorXY:
		pd.type = TEDType_Vector2D;
		pd.size = 8;
		break;
	case DPT_String:
		pd.type = TEDType_String;
		pd.readMode = ReadMode_ProxyString;
		pd.size = kStringShadowSize;
		break;
	default:
		return;
	}

	cd.props.push_back(std::move(pd));
}

static void FlattenSendTable(ClassDesc &cd, SendTable *table, int baseOffset, const std::string &prefix)
{
	const int count = table->GetNumProps();
	for (int i = 0; i < count; i++)
	{
		SendProp *prop = table->GetProp(i);
		const int flags = prop->GetFlags();

		if (flags & SPROP_EXCLUDE)       // declared in the table but never networked
			continue;
		if (flags & SPROP_INSIDEARRAY)   // element template, emitted through its DPT_Array parent
			continue;

		const char *pname = prop->GetName();

		switch (prop->GetType())
		{
		case DPT_DataTable:
		{
			SendTable *sub = prop->GetDataTable();
			if (!sub)
				break;
			// "baseclass" is inheritance, not a real member: keep paths short.
			const std::string childPrefix = strcmp(pname, "baseclass") == 0 ? prefix : JoinPath(prefix, pname);
			FlattenSendTable(cd, sub, baseOffset + prop->GetOffset(), childPrefix);
			break;
		}
		case DPT_Array:
		{
			const SendProp *elem = prop->GetArrayProp();
			if (!elem)
				break;
			int n = prop->GetNumElements();
			if (n > kMaxArrayElements)
				n = kMaxArrayElements;
			const int stride = prop->GetElementStride();
			for (int e = 0; e < n; e++)
			{
				char name[128];
				snprintf(name, sizeof(name), "%s[%d]", pname, e);
				AddNetLeaf(cd, elem, baseOffset + elem->GetOffset() + stride * e, name, prefix, table->GetName());
			}
			break;
		}
		default:
			AddNetLeaf(cd, prop, baseOffset + prop->GetOffset(), pname, prefix, table->GetName());
			break;
		}
	}
}

const ClassDesc *GetNetClassDesc(ServerClass *sc)
{
	if (!sc)
		return nullptr;

	auto it = g_NetCache.find(sc->GetName());
	if (it != g_NetCache.end())
		return it->second.get();

	auto cd = std::make_unique<ClassDesc>();
	cd->name = sc->GetName();
	cd->domain = TEDDomain_Net;
	FlattenSendTable(*cd, sc->m_pTable, 0, "");

	const ClassDesc *result = cd.get();
	g_NetCache[cd->name] = std::move(cd);
	return result;
}

const ClassDesc *GetNetClassDesc(const char *netclass)
{
	return GetNetClassDesc(gamehelpers->FindServerClass(netclass));
}

const ClassDesc *GetNetDescForEntity(CBaseEntity *entity)
{
	return entity ? GetNetClassDesc(gamehelpers->FindEntityServerClass(entity)) : nullptr;
}

// ---------------------------------------------------------------------------------------------
// Data domain
// ---------------------------------------------------------------------------------------------

static bool ClassifyDataField(const typedescription_t *td, PropDesc &pd, int stride)
{
	auto intLike = [&](int natural)
	{
		pd.type = TEDType_Int;
		pd.size = (stride == 1 || stride == 2 || stride == 4 || stride == 8) ? stride : natural;
	};

	switch (td->fieldType)
	{
	case FIELD_FLOAT:
	case FIELD_TIME:
		pd.type = TEDType_Float; pd.size = 4; return true;
	case FIELD_VECTOR:
	case FIELD_POSITION_VECTOR:
		pd.type = TEDType_Vector; pd.size = 12; return true;
	case FIELD_VECTOR2D:
	case FIELD_INTERVAL:
		pd.type = TEDType_Vector2D; pd.size = 8; return true;
	case FIELD_QUATERNION:
		pd.type = TEDType_Quaternion; pd.size = 16; return true;
	case FIELD_INTEGER:
	case FIELD_TICK:
	case FIELD_MODELINDEX:
	case FIELD_MATERIALINDEX:
		intLike(4); return true;
	case FIELD_SHORT:
		intLike(2); return true;
	case FIELD_CHARACTER:
		intLike(1); return true;
	case FIELD_INTEGER64:
		intLike(8); return true;
	case FIELD_BOOLEAN:
		pd.type = TEDType_Bool; pd.size = (stride == 1 || stride == 4) ? stride : 1; return true;
	case FIELD_COLOR32:
		pd.type = TEDType_Color; pd.size = 4; return true;
	case FIELD_EHANDLE:
		pd.type = TEDType_EHandle; pd.size = 4; return true;
	case FIELD_CLASSPTR:
	case FIELD_EDICT:
		pd.type = TEDType_Pointer; pd.size = stride > 0 ? stride : (int)sizeof(void *); return true;
	case FIELD_STRING:
	case FIELD_MODELNAME:
	case FIELD_SOUNDNAME:
		pd.type = TEDType_String; pd.readMode = ReadMode_StringT; pd.size = kStringShadowSize; return true;
	case FIELD_VMATRIX:
	case FIELD_VMATRIX_WORLDSPACE:
	case FIELD_MATRIX3X4_WORLDSPACE:
		pd.type = TEDType_Raw; pd.size = stride > 0 ? stride : 48; return true;
	default:
		return false;   // FIELD_VOID, FIELD_CUSTOM, FIELD_INPUT, FIELD_FUNCTION, ...
	}
}

static void FlattenDataMapChain(ClassDesc &cd, datamap_t *map, int baseOffset, const std::string &prefix);

static void FlattenDataFields(ClassDesc &cd, datamap_t *map, int baseOffset, const std::string &prefix)
{
	for (int i = 0; i < map->dataNumFields; i++)
	{
		const typedescription_t *td = &map->dataDesc[i];

		if (!td->fieldName)
			continue;
		if (td->flags & (FTYPEDESC_INPUT | FTYPEDESC_OUTPUT))   // I/O plumbing, not state
			continue;

		const int count = td->fieldSize > 0 ? td->fieldSize : 1;
		const int total = td->fieldSizeInBytes;
		const int stride = count > 0 && total > 0 ? total / count : 0;
		const int offset = baseOffset + TD_OFFS(td);

		if (td->fieldType == FIELD_EMBEDDED)
		{
			if (!td->td)
				continue;
			for (int e = 0; e < count && e < kMaxArrayElements; e++)
			{
				char name[128];
				if (count > 1) snprintf(name, sizeof(name), "%s[%d]", td->fieldName, e);
				else           snprintf(name, sizeof(name), "%s", td->fieldName);
				FlattenDataMapChain(cd, td->td, offset + stride * e, JoinPath(prefix, name));
			}
			continue;
		}

		PropDesc proto;
		proto.domain = TEDDomain_Data;
		proto.declaredIn = map->dataClassName ? map->dataClassName : "";
		proto.flags = td->flags;
		if ((td->flags & FTYPEDESC_KEY) && td->externalName)
			proto.keyName = td->externalName;

		// char[N] is a string, not N separate bytes.
		if (td->fieldType == FIELD_CHARACTER && count > 1)
		{
			PropDesc pd = proto;
			pd.type = TEDType_String;
			pd.size = count;
			pd.name = td->fieldName;
			pd.path = JoinPath(prefix, pd.name);
			pd.offset = offset;
			cd.props.push_back(std::move(pd));
			continue;
		}

		PropDesc probe = proto;
		if (!ClassifyDataField(td, probe, stride))
			continue;

		for (int e = 0; e < count && e < kMaxArrayElements; e++)
		{
			PropDesc pd = probe;
			char name[128];
			if (count > 1) snprintf(name, sizeof(name), "%s[%d]", td->fieldName, e);
			else           snprintf(name, sizeof(name), "%s", td->fieldName);
			pd.name = name;
			pd.path = JoinPath(prefix, pd.name);
			pd.offset = offset + (count > 1 ? (stride > 0 ? stride : pd.size) * e : 0);
			cd.props.push_back(std::move(pd));
		}
	}
}

static void FlattenDataMapChain(ClassDesc &cd, datamap_t *map, int baseOffset, const std::string &prefix)
{
	// Base classes first, so output reads like the C++ declaration order.
	std::vector<datamap_t *> chain;
	for (datamap_t *m = map; m; m = m->baseMap)
		chain.push_back(m);
	for (auto it = chain.rbegin(); it != chain.rend(); ++it)
		FlattenDataFields(cd, *it, baseOffset, prefix);
}

const ClassDesc *GetDataMapDesc(datamap_t *map)
{
	if (!map)
		return nullptr;

	auto it = g_DataCache.find(map);
	if (it != g_DataCache.end())
		return it->second.get();

	auto cd = std::make_unique<ClassDesc>();
	cd->name = map->dataClassName ? map->dataClassName : "";
	cd->domain = TEDDomain_Data;
	FlattenDataMapChain(*cd, map, 0, "");

	const ClassDesc *result = cd.get();
	g_DataCache[map] = std::move(cd);
	return result;
}

const ClassDesc *GetDataDescForEntity(CBaseEntity *entity)
{
	return entity ? GetDataMapDesc(gamehelpers->GetDataMap(entity)) : nullptr;
}

// ---------------------------------------------------------------------------------------------
// Conn domain
// ---------------------------------------------------------------------------------------------

const ClassDesc *GetConnDescForEntity(CBaseEntity *entity)
{
	datamap_t *map = entity ? gamehelpers->GetDataMap(entity) : nullptr;
	if (!map)
		return nullptr;

	auto it = g_ConnCache.find(map);
	if (it != g_ConnCache.end())
		return it->second.get();

	auto cd = std::make_unique<ClassDesc>();
	cd->name = map->dataClassName ? map->dataClassName : "";
	cd->domain = TEDDomain_Conn;

	// Base classes first, like the data domain.
	std::vector<datamap_t *> chain;
	for (datamap_t *m = map; m; m = m->baseMap)
		chain.push_back(m);

	for (auto c = chain.rbegin(); c != chain.rend(); ++c)
	{
		datamap_t *m = *c;
		for (int i = 0; i < m->dataNumFields; i++)
		{
			const typedescription_t *td = &m->dataDesc[i];

			if (td->fieldType != FIELD_CUSTOM || !(td->flags & FTYPEDESC_OUTPUT))
				continue;
			if (!td->externalName || td->externalName[0] == '\0')
				continue;

			PropDesc pd;
			pd.domain = TEDDomain_Conn;
			pd.type = TEDType_Connections;
			pd.readMode = ReadMode_Connections;
			pd.name = td->externalName;
			pd.path = td->externalName;
			pd.declaredIn = m->dataClassName ? m->dataClassName : "";
			pd.keyName = td->fieldName ? td->fieldName : "";
			pd.offset = TD_OFFS(td);
			pd.size = kConnStateSize;
			pd.flags = td->flags;
			cd->props.push_back(std::move(pd));
		}
	}

	const ClassDesc *result = cd.get();
	g_ConnCache[map] = std::move(cd);
	return result;
}

void ClearDescriptorCaches()
{
	g_NetCache.clear();
	g_DataCache.clear();
	g_ConnCache.clear();
}
