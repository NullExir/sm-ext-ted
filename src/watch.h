#ifndef _INCLUDE_TED_WATCH_H_
#define _INCLUDE_TED_WATCH_H_

#include "ted_types.h"
#include <sp_vm_types.h>

namespace SourceMod { class IForward; }
using SourceMod::IForward;

class CBaseEntity;

// Sample points. An event is tagged with the sample point that DETECTED it, i.e. the change
// happened somewhere between the previous sample point and this one.
enum BuiltinPhase
{
	Phase_GameFramePre = 0,   // top of IServerGameDLL::GameFrame
	Phase_GameFramePost,      // end of GameFrame (all think/physics/game logic ran)
	Phase_UsercmdsPre,        // IServerGameClients::ProcessUsercmds
	Phase_UsercmdsPost,
	Phase_ClientUpdate,       // IServerGameDLL::PreClientUpdate, right before the engine builds snapshots
	Phase_Diff,               // manual TED_Diff
	Phase_BuiltinCount
};

int         Phase_Register(const char *label);   // builtin ids are fixed, custom ones are created on demand
const char *Phase_Name(int phase);
void        Phase_SetMask(unsigned mask);        // bit n enables builtin phase n; default: all
unsigned    Phase_GetMask();

struct TrackedProp
{
	const PropDesc       *desc = nullptr;
	std::vector<uint8_t>  last;
	std::vector<uint8_t>  baseline;
	bool                  muted = false;
	uint32_t              changes = 0;        // total detected changes
	uint32_t              ticksChanged = 0;   // distinct ticks with at least one change
	int                   lastChangeTick = -1;
};

struct Watch
{
	int          id = 0;
	int          owner = 0;           // opaque to the extension (e.g. client index), for grouping
	cell_t       ref = 0;             // entity reference (index + serial)
	int          entIndex = 0;
	int          domains = 0;
	bool         alive = true;
	bool         paused = false;
	bool         hasBaseline = false;
	int          lastObservedTick = -1;
	uint32_t     ticksObserved = 0;
	std::string  classname, netclass, datamap;
	std::vector<TrackedProp>  props;
	std::vector<std::string>  mutes;
};

void   Watch_Init(IForward *onChange, IForward *onEnded);
void   Watch_Shutdown();

int    Watch_Create(CBaseEntity *entity, int domains, int owner);   // 0 on failure
bool   Watch_Remove(int id);
int    Watch_RemoveOwner(int owner);
Watch *Watch_Find(int id);
std::vector<int> Watch_Ids(int owner = -1);

void   Watch_SetPaused(int id, bool paused);   // id 0 = all watches
bool   Watch_SetMute(int id, const char *pattern, bool mute);
void   Watch_ClearMutes(int id);
void   Watch_ResetStats(int id);   // id 0 = all; restarts the noise statistics window
bool   Watch_Snapshot(int id);
bool   Watch_Diff(int id);

void   Watch_Sample(int phase);   // detect changes now
void   Watch_EndTick();           // called once per tick after the last sample: counters + flush
void   Watch_Flush();             // deliver queued events to plugins

#endif
