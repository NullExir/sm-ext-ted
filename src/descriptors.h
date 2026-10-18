#ifndef _INCLUDE_TED_DESCRIPTORS_H_
#define _INCLUDE_TED_DESCRIPTORS_H_

#include "ted_types.h"

class CBaseEntity;
struct datamap_t;
class ServerClass;

// Flattened, cached property descriptors. Pointers stay valid until the extension unloads.

// Net domain: every networked leaf of a server class, nested tables resolved to absolute
// entity offsets (same convention as SourceMod's FindSendPropInfo).
const ClassDesc *GetNetClassDesc(const char *netclass);
const ClassDesc *GetNetClassDesc(ServerClass *sc);

// Data domain: every value field of the datamap chain (base classes first).
const ClassDesc *GetDataMapDesc(datamap_t *map);

// Convenience wrappers resolving the entity's netclass/datamap first.
const ClassDesc *GetNetDescForEntity(CBaseEntity *entity);
const ClassDesc *GetDataDescForEntity(CBaseEntity *entity);

// Conn domain: one pseudo property per output of the entity's datamap chain (base classes first).
// The value is a connection list summary, see io.h.
const ClassDesc *GetConnDescForEntity(CBaseEntity *entity);

void ClearDescriptorCaches();

#endif
