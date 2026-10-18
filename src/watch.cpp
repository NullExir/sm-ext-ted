#include "watch.h"
#include "descriptors.h"
#include "values.h"
#include "extension.h"

#include <datamap.h>
#include <server_class.h>

#include <algorithm>
#include <ctype.h>
#include <deque>
#include <string.h>

// ---------------------------------------------------------------------------------------------
// Phases
// ---------------------------------------------------------------------------------------------

static std::vector<std::string> g_Phases = {
	"GameFrame.Pre", "GameFrame.Post", "Usercmds.Pre", "Usercmds.Post", "ClientUpdate", "Diff",
};
static unsigned g_PhaseMask = ~0u;

int Phase_Register(const char *label)
{
	for (size_t i = 0; i < g_Phases.size(); i++)
	{
		if (g_Phases[i] == label)
			return (int)i;
	}
	g_Phases.push_back(label);
	return (int)g_Phases.size() - 1;
}

const char *Phase_Name(int phase)
{
	return phase >= 0 && phase < (int)g_Phases.size() ? g_Phases[phase].c_str() : "?";
}

void Phase_SetMask(unsigned mask) { g_PhaseMask = mask; }
unsigned Phase_GetMask() { return g_PhaseMask; }

static bool PhaseEnabled(int phase)
{
	return phase >= Phase_BuiltinCount || (g_PhaseMask & (1u << phase)) != 0;
}

// ---------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------

struct ChangeEvent
{
	int                  watchId;
	int                  owner;
	int                  tick;
	int                  phase;
	int                  entIndex;
	const PropDesc      *desc;
	std::vector<uint8_t> oldv, newv;
	uint32_t             count;
};

struct EndedEvent
{
	int    watchId;
	int    owner;
	cell_t ref;
	std::string classname;
};

static const size_t kMaxQueuedEvents = 20000;

static std::vector<Watch>       g_Watches;
static std::deque<ChangeEvent>  g_Events;
static std::vector<EndedEvent>  g_Ended;
static size_t                   g_Dropped = 0;
static int                      g_NextId = 0;
static IForward                *g_OnChange = nullptr;
static IForward                *g_OnEnded = nullptr;

void Watch_Init(IForward *onChange, IForward *onEnded)
{
	g_OnChange = onChange;
	g_OnEnded = onEnded;
}

void Watch_Shutdown()
{
	g_Watches.clear();
	g_Events.clear();
	g_Ended.clear();
	g_OnChange = g_OnEnded = nullptr;
}

// ---------------------------------------------------------------------------------------------
// Mutes
// ---------------------------------------------------------------------------------------------

static bool GlobMatch(const char *pat, const char *str)
{
	const char *star = nullptr, *resume = nullptr;
	while (*str)
	{
		if (*pat == '*')
		{
			star = pat++;
			resume = str;
		}
		else if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*str))
		{
			pat++;
			str++;
		}
		else if (star)
		{
			pat = star + 1;
			str = ++resume;
		}
		else
			return false;
	}
	while (*pat == '*')
		pat++;
	return *pat == '\0';
}

static bool IsMutedBy(const std::string &pattern, const PropDesc &d)
{
	const char *p = pattern.c_str();
	if (!strncasecmp(p, "net:", 4))
	{
		if (d.domain != TEDDomain_Net) return false;
		p += 4;
	}
	else if (!strncasecmp(p, "data:", 5))
	{
		if (d.domain != TEDDomain_Data) return false;
		p += 5;
	}
	else if (!strncasecmp(p, "conn:", 5))
	{
		if (d.domain != TEDDomain_Conn) return false;
		p += 5;
	}
	return GlobMatch(p, d.name.c_str()) || GlobMatch(p, d.path.c_str());
}

static void RecomputeMutes(Watch &w)
{
	for (auto &tp : w.props)
	{
		tp.muted = false;
		for (auto &m : w.mutes)
		{
			if (IsMutedBy(m, *tp.desc)) { tp.muted = true; break; }
		}
	}
}

bool Watch_SetMute(int id, const char *pattern, bool mute)
{
	Watch *w = Watch_Find(id);
	if (!w)
		return false;

	auto it = std::find(w->mutes.begin(), w->mutes.end(), pattern);
	if (mute && it == w->mutes.end())
		w->mutes.push_back(pattern);
	else if (!mute && it != w->mutes.end())
		w->mutes.erase(it);

	RecomputeMutes(*w);
	return true;
}

void Watch_ClearMutes(int id)
{
	if (Watch *w = Watch_Find(id))
	{
		w->mutes.clear();
		RecomputeMutes(*w);
	}
}

// ---------------------------------------------------------------------------------------------
// Watch lifecycle
// ---------------------------------------------------------------------------------------------

Watch *Watch_Find(int id)
{
	for (auto &w : g_Watches)
	{
		if (w.id == id)
			return &w;
	}
	return nullptr;
}

std::vector<int> Watch_Ids(int owner)
{
	std::vector<int> ids;
	for (auto &w : g_Watches)
	{
		if (owner < 0 || w.owner == owner)
			ids.push_back(w.id);
	}
	return ids;
}

static void AddProps(Watch &w, const ClassDesc *cd, CBaseEntity *entity)
{
	if (!cd)
		return;
	uint8_t buf[kStringShadowSize];
	for (const PropDesc &pd : cd->props)
	{
		TrackedProp tp;
		tp.desc = &pd;
		ReadProp(pd, entity, w.entIndex, buf);
		tp.last.assign(buf, buf + pd.size);
		w.props.push_back(std::move(tp));
	}
}

int Watch_Create(CBaseEntity *entity, int domains, int owner)
{
	if (!entity)
		return 0;

	Watch w;
	w.owner = owner;
	w.ref = gamehelpers->EntityToReference(entity);
	w.entIndex = gamehelpers->ReferenceToIndex(w.ref);

	const char *cn = gamehelpers->GetEntityClassname(entity);
	w.classname = cn ? cn : "";

	if (ServerClass *sc = gamehelpers->FindEntityServerClass(entity))
		w.netclass = sc->GetName();
	if (datamap_t *map = gamehelpers->GetDataMap(entity))
		w.datamap = map->dataClassName ? map->dataClassName : "";

	if (domains & TEDDomain_Net)
	{
		if (const ClassDesc *cd = GetNetDescForEntity(entity))
		{
			AddProps(w, cd, entity);
			w.domains |= TEDDomain_Net;
		}
	}
	if (domains & TEDDomain_Data)
	{
		if (const ClassDesc *cd = GetDataDescForEntity(entity))
		{
			AddProps(w, cd, entity);
			w.domains |= TEDDomain_Data;
		}
	}

	if (domains & TEDDomain_Conn)
	{
		if (const ClassDesc *cd = GetConnDescForEntity(entity))
		{
			AddProps(w, cd, entity);
			w.domains |= TEDDomain_Conn;
		}
	}

	// Asking for no domains at all is valid: a watch without properties still tracks the entity
	// (alive/gone) and lets a plugin hang its own per-entity hooks (inputs, outputs) off it.
	if (!w.domains && domains != 0)
		return 0;

	w.id = ++g_NextId;
	g_Watches.push_back(std::move(w));
	return g_Watches.back().id;
}

bool Watch_Remove(int id)
{
	auto it = std::find_if(g_Watches.begin(), g_Watches.end(), [id](const Watch &w) { return w.id == id; });
	if (it == g_Watches.end())
		return false;
	g_Watches.erase(it);
	return true;
}

int Watch_RemoveOwner(int owner)
{
	size_t before = g_Watches.size();
	g_Watches.erase(std::remove_if(g_Watches.begin(), g_Watches.end(),
		[owner](const Watch &w) { return w.owner == owner; }), g_Watches.end());
	return (int)(before - g_Watches.size());
}

void Watch_SetPaused(int id, bool paused)
{
	for (auto &w : g_Watches)
	{
		if (id == 0 || w.id == id)
		{
			// Re-baseline on resume so a long pause does not dump one giant diff.
			if (w.paused && !paused)
			{
				if (CBaseEntity *ent = gamehelpers->ReferenceToEntity(w.ref))
				{
					uint8_t buf[kStringShadowSize];
					for (auto &tp : w.props)
					{
						ReadProp(*tp.desc, ent, w.entIndex, buf);
						tp.last.assign(buf, buf + tp.desc->size);
					}
				}
			}
			w.paused = paused;
		}
	}
}

// ---------------------------------------------------------------------------------------------
// Detection
// ---------------------------------------------------------------------------------------------

static void PushEvent(Watch &w, TrackedProp &tp, int phase, int tick,
                      const std::vector<uint8_t> &oldv, const uint8_t *newv)
{
	if (g_Events.size() >= kMaxQueuedEvents)
	{
		g_Events.pop_front();
		g_Dropped++;
	}

	ChangeEvent ev;
	ev.watchId = w.id;
	ev.owner = w.owner;
	ev.tick = tick;
	ev.phase = phase;
	ev.entIndex = w.entIndex;
	ev.desc = tp.desc;
	ev.oldv = oldv;
	ev.newv.assign(newv, newv + tp.desc->size);
	ev.count = tp.changes;
	g_Events.push_back(std::move(ev));
}

static void SampleWatch(Watch &w, int phase, int tick)
{
	CBaseEntity *ent = gamehelpers->ReferenceToEntity(w.ref);
	if (!ent)
	{
		if (w.alive)
		{
			w.alive = false;
			g_Ended.push_back({w.id, w.owner, w.ref, w.classname});
		}
		return;
	}
	w.alive = true;

	if (w.lastObservedTick != tick)
	{
		w.lastObservedTick = tick;
		w.ticksObserved++;
	}

	uint8_t cur[kStringShadowSize];
	for (auto &tp : w.props)
	{
		const int size = tp.desc->size;
		ReadProp(*tp.desc, ent, w.entIndex, cur);

		// Bit-exact compare: floats are never rounded to text first.
		if (memcmp(cur, tp.last.data(), size) == 0)
			continue;

		tp.changes++;
		if (tp.lastChangeTick != tick)
		{
			tp.ticksChanged++;
			tp.lastChangeTick = tick;
		}

		// Muting only suppresses delivery. Counters above keep running so noise stats stay honest.
		if (!tp.muted)
			PushEvent(w, tp, phase, tick, tp.last, cur);

		memcpy(tp.last.data(), cur, size);
	}
}

void Watch_Sample(int phase)
{
	if (g_Watches.empty() || !PhaseEnabled(phase))
		return;

	const int tick = gpGlobals->tickcount;
	for (auto &w : g_Watches)
	{
		if (!w.paused)
			SampleWatch(w, phase, tick);
	}
}

void Watch_EndTick()
{
	Watch_Flush();
}

void Watch_ResetStats(int id)
{
	for (auto &w : g_Watches)
	{
		if (id != 0 && w.id != id)
			continue;
		w.ticksObserved = 0;
		w.lastObservedTick = -1;
		for (auto &tp : w.props)
		{
			tp.changes = 0;
			tp.ticksChanged = 0;
			tp.lastChangeTick = -1;
		}
	}
}

bool Watch_Snapshot(int id)
{
	Watch *w = Watch_Find(id);
	if (!w)
		return false;

	SampleWatch(*w, Phase_Diff, gpGlobals->tickcount);
	for (auto &tp : w->props)
		tp.baseline = tp.last;
	w->hasBaseline = true;
	return true;
}

bool Watch_Diff(int id)
{
	Watch *w = Watch_Find(id);
	if (!w || !w->hasBaseline)
		return false;

	const int tick = gpGlobals->tickcount;
	SampleWatch(*w, Phase_Diff, tick);

	for (auto &tp : w->props)
	{
		if (tp.muted || tp.baseline == tp.last)
			continue;
		PushEvent(*w, tp, Phase_Diff, tick, tp.baseline, tp.last.data());
		g_Events.back().count = 0;   // 0 = manual comparison, not a live detection
	}

	Watch_Flush();
	return true;
}

// ---------------------------------------------------------------------------------------------
// Delivery
// ---------------------------------------------------------------------------------------------

void Watch_Flush()
{
	if (g_Dropped)
	{
		smutils->LogMessage(myself, "Event queue overflowed, dropped %u oldest changes", (unsigned)g_Dropped);
		g_Dropped = 0;
	}

	// Plugins may call back into us (TED_Unwatch ...) while receiving events: detach first.
	std::deque<ChangeEvent> events;
	events.swap(g_Events);
	std::vector<EndedEvent> ended;
	ended.swap(g_Ended);

	if (g_OnEnded && g_OnEnded->GetFunctionCount())
	{
		for (auto &e : ended)
		{
			g_OnEnded->PushCell(e.watchId);
			g_OnEnded->PushCell(e.owner);
			g_OnEnded->PushCell(e.ref);
			g_OnEnded->PushString(e.classname.c_str());
			g_OnEnded->Execute(nullptr);
		}
	}

	if (!g_OnChange || !g_OnChange->GetFunctionCount())
		return;

	char oldStr[512], newStr[512];
	for (auto &e : events)
	{
		FormatValue(*e.desc, e.oldv.data(), oldStr, sizeof(oldStr));
		FormatValue(*e.desc, e.newv.data(), newStr, sizeof(newStr));

		g_OnChange->PushCell(e.watchId);
		g_OnChange->PushCell(e.owner);
		g_OnChange->PushCell(e.tick);
		g_OnChange->PushString(Phase_Name(e.phase));
		g_OnChange->PushCell(e.entIndex);
		g_OnChange->PushCell((cell_t)e.desc->domain);
		g_OnChange->PushString(e.desc->path.c_str());
		g_OnChange->PushString(e.desc->name.c_str());
		g_OnChange->PushString(oldStr);
		g_OnChange->PushString(newStr);
		g_OnChange->PushCell(e.desc->offset);
		g_OnChange->PushCell((cell_t)e.count);
		g_OnChange->Execute(nullptr);
	}
}
