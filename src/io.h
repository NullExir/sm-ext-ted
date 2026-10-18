#ifndef _INCLUDE_TED_IO_H_
#define _INCLUDE_TED_IO_H_

#include "ted_types.h"
#include <sp_vm_types.h>
#include <stddef.h>
#include <stdint.h>

// Entity I/O support (merged from sm-ext-outputinfo): keyvalue / input / output enumeration,
// output connection lists (CEventAction chains) and their change tracking.

// What the watch system keeps as the "value" of one output: the connection count plus a hash over
// every connection's id stamp, times-to-fire and delay. A connection added, deleted or used up
// (AddOutput, DeleteOutput, OnlyOnce ...) changes it.
struct ConnState
{
	int32_t  count;
	uint32_t pad;      // always 0, keeps memcmp deterministic
	uint64_t hash;
};

static const int kConnStateSize = (int)sizeof(ConnState);

// `output` points at the CBaseEntityOutput inside the entity. Writes kConnStateSize bytes.
void ReadConnections(const void *output, uint8_t *out);
void FormatConnections(const uint8_t *data, char *out, size_t len);

// Loads tentdev.games.txt. Only the connection delete natives need it, so a failure is logged
// and never prevents the extension from loading.
void IO_Init();
void IO_Shutdown();

extern const sp_nativeinfo_t g_TEDIONativeList[];

#endif
