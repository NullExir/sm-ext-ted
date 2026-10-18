#if defined _tentdev_included
	#endinput
#endif
#define _tentdev_included

/**
 * tEntDev extension API.
 *
 * Three different things are kept strictly apart:
 *
 *   Network class  ServerClass (e.g. CTerrorPlayer) and its SendTable chain. What the engine
 *                  replicates. Enumerate with TED_ForEachNetClass.
 *   Netprop        One SendProp leaf of a network class (Prop_Send).        domain TEDDomain_Net
 *   Datamap field  One typedescription_t of the C++ class chain (Prop_Data). domain TEDDomain_Data
 *
 * The same name (m_iHealth) can exist in both domains with different offsets and meaning, so
 * every result carries its domain.
 *
 * A fourth thing, entity I/O, is merged in from sm-ext-outputinfo:
 *
 *   Output connection  One CEventAction of an entity output (OnTrigger -> door,Open,,0,-1).
 *                      Watched like a property in domain TEDDomain_Conn (the "value" of an output is
 *                      its connection list summary, so AddOutput / DeleteOutput / OnlyOnce show up
 *                      as changes). Listing and deleting connections: TED_DescribeConnections.
 *   Keyvalues, inputs, outputs of an entity: TED_DescribeKeys / TED_DescribeInputs / TED_DescribeOutputs.
 *
 * Firing of outputs and acceptance of inputs are events, not state: hook them from the plugin
 * (HookSingleEntityOutput, DHooks on AcceptInput). The UI plugin does this.
 *
 * Change detection is not timer based. Watched entities are compared bit-exactly against a
 * shadow copy at fixed sample points inside each server tick; every change is tagged with the
 * sample point that detected it (see TED_OnChange) and delivered once per tick.
 */

// Bit values, usable as a mask for `domains` parameters.
#define TEDDomain_Net   (1)
#define TEDDomain_Data  (2)
#define TEDDomain_Conn  (4)
#define TEDDomain_Both  (3)    // net + data, kept for old plugins
#define TEDDomain_All   (7)

enum TEDType
{
	TEDType_Int = 0,
	TEDType_Float,
	TEDType_Vector,
	TEDType_Vector2D,
	TEDType_Quaternion,
	TEDType_String,
	TEDType_Bool,
	TEDType_Color,
	TEDType_EHandle,
	TEDType_Pointer,
	TEDType_Raw,
	TEDType_Connections,
};

// Engine independent category of a field type or variant_t type.
enum TEDValueKind
{
	TEDValue_None = 0,   // FIELD_VOID
	TEDValue_Int,
	TEDValue_Float,
	TEDValue_String,
	TEDValue_Vector,
	TEDValue_Entity,
	TEDValue_Color,
	TEDValue_Bool,
	TEDValue_Other,      // not representable as simple text
};

// Built-in sample points, for TED_SetPhaseMask. Phase names reported by TED_OnChange:
//   "GameFrame.Pre"   changed since the previous tick ended (engine, network, other extensions)
//   "Usercmds.Pre"    changed since the previous sample point, before ProcessUsercmds ran
//   "Usercmds.Post"   changed inside ProcessUsercmds
//   "GameFrame.Post"  changed during the game frame (think, physics, game logic)
//   "ClientUpdate"    changed after the game frame, right before snapshots are built
//   "Diff"            reported by TED_Diff (manual comparison against TED_Snapshot)
//   <custom>          any label passed to TED_Sample
#define TED_PHASE_GAMEFRAME_PRE   (1 << 0)
#define TED_PHASE_GAMEFRAME_POST  (1 << 1)
#define TED_PHASE_USERCMDS_PRE    (1 << 2)
#define TED_PHASE_USERCMDS_POST   (1 << 3)
#define TED_PHASE_CLIENTUPDATE    (1 << 4)
#define TED_PHASE_ALL             (0x7FFFFFFF)

/**
 * Describes one network class.
 * @param netclass   Network class name (ServerClass).
 * @param sendTable  Name of its root SendTable.
 * @param numProps   Number of flattened netprop leaves.
 */
typedef TEDNetClassCallback = function void (const char[] netclass, const char[] sendTable, int numProps, any data);

/**
 * Describes one property. Used for classes (value is empty) and for entities (value is current).
 * @param domain      TEDDomain_Net or TEDDomain_Data.
 * @param path        Dotted path including the leaf, array elements as name[3].
 * @param name        Leaf name.
 * @param declaredIn  Net: SendTable name. Data: datamap class that declares the field.
 * @param offset      Absolute byte offset from the entity base.
 * @param size        Bytes occupied (strings: shadow buffer size).
 * @param type        Value type.
 * @param bits        Net only: wire bits, else 0.
 * @param flags       Net: SPROP_* flags. Data: FTYPEDESC_* flags.
 */
typedef TEDDescCallback = function void (int domain, const char[] path, const char[] name, const char[] declaredIn, int offset, int size, TEDType type, int bits, int flags, const char[] value, any data);

/**
 * One keyvalue of an entity (a datamap field the mapper can set).
 * @param key         Mapper facing name, what DispatchKeyValue takes.
 * @param member      Datamap path of the field (C++ member name).
 * @param declaredIn  Datamap class that declares it.
 * @param type        Value type.
 * @param offset      Absolute byte offset from the entity base.
 * @param value       Current value.
 */
typedef TEDKeyCallback = function void (const char[] key, const char[] member, const char[] declaredIn, TEDType type, int offset, const char[] value, any data);

/**
 * One input the entity accepts.
 * @param name       Name AcceptEntityInput takes.
 * @param member     C++ input function name.
 * @param declaredIn Datamap class that declares it.
 * @param paramType  Engine field type name of its parameter, "FIELD_VOID" when it takes none.
 */
typedef TEDInputCallback = function void (const char[] name, const char[] member, const char[] declaredIn, const char[] paramType, any data);

/**
 * One output of the entity.
 * @param name         Mapper facing name (OnTrigger), what HookSingleEntityOutput takes.
 * @param member       C++ member name (m_OnTrigger).
 * @param declaredIn   Datamap class that declares it.
 * @param valueType    Engine field type name of the last value it fired with ("FIELD_VOID" if none).
 * @param connections  Number of connections.
 * @param value        Last value it fired with, empty if none.
 */
typedef TEDOutputCallback = function void (const char[] name, const char[] member, const char[] declaredIn, const char[] valueType, int connections, const char[] value, any data);

/**
 * One connection of an output, as written in the map: target,input,parameter,delay,timesToFire.
 * @param id  Unique id of the connection. The `outputID` of the input it triggers carries the same id.
 */
typedef TEDConnectionCallback = function void (int index, const char[] target, const char[] input, const char[] parameter, float delay, int timesToFire, int id, any data);

typedef TEDWatchCallback = function void (int watch, int owner, int entity, int domains, bool alive, bool paused, const char[] classname, const char[] netclass, const char[] datamap, int numProps, any data);

typedef TEDNoiseCallback = function void (int domain, const char[] path, int changes, int ticksChanged, int ticksObserved, any data);

/**
 * Calls cb for every network class the server knows. Returns how many.
 */
native int TED_ForEachNetClass(TEDNetClassCallback cb, any data = 0);

/**
 * Calls cb for every netprop of a network class (no entity needed). Returns the count, or -1
 * if the class does not exist.
 */
native int TED_DescribeNetClass(const char[] netclass, TEDDescCallback cb, any data = 0);

/**
 * Calls cb for every property of an entity in the requested domains, including current values.
 * Returns the number of properties reported.
 */
native int TED_Describe(int entity, int domains, TEDDescCallback cb, any data = 0);

/**
 * Gets the network class and the (most derived) datamap class name of an entity.
 */
native bool TED_GetEntityClasses(int entity, char[] netclass, int netclassLen, char[] datamap, int datamapLen);

/**
 * Writes a property. `path` is the full path or an unambiguous leaf name. Supports ints, bools,
 * floats, vectors and colors. Net writes also flag the edict as changed.
 * On failure, `error` describes why.
 */
native bool TED_SetValue(int entity, int domain, const char[] path, const char[] value, char[] error, int errorLen);

/**
 * Calls cb for every keyvalue of an entity with its current value, in declaration order (base
 * class first). Returns how many.
 */
native int TED_DescribeKeys(int entity, TEDKeyCallback cb, any data = 0);

/**
 * Calls cb for every input an entity accepts, most derived class first. Returns how many.
 */
native int TED_DescribeInputs(int entity, TEDInputCallback cb, any data = 0);

/**
 * Calls cb for every output of an entity, most derived class first. Returns how many.
 */
native int TED_DescribeOutputs(int entity, TEDOutputCallback cb, any data = 0);

/**
 * Calls cb for every connection of one output. `output` is the mapper facing name (OnTrigger,
 * case-insensitive) or the member name. Returns the number of connections, or -1 if the entity
 * has no such output. The connections are copied first, so the callback may delete them.
 */
native int TED_DescribeConnections(int entity, const char[] output, TEDConnectionCallback cb, any data = 0);

/**
 * Deletes one connection (1 = deleted, 0 = no such index, -1 = no such output) or all of them
 * (returns how many, -1 = no such output). Needs CEventAction::operator delete in
 * tentdev.games.txt (Linux only on L4D2), otherwise they throw an error.
 */
native int TED_DeleteConnection(int entity, const char[] output, int index);
native int TED_ClearConnections(int entity, const char[] output);

/**
 * Engine field type name ("FIELD_INTEGER") and category of a field type. Field type numbers differ
 * between engines, which is why plugins cannot decode a variant_t type themselves.
 */
native int TED_GetFieldTypeName(int fieldType, char[] name, int maxlen);
native TEDValueKind TED_GetFieldTypeKind(int fieldType);

/**
 * Starts watching an entity in the given domains. `owner` is an opaque grouping key (typically
 * a client index). Returns a watch id (> 0), or 0 on failure. domains = 0 is valid and creates a
 * watch without properties: it still tracks the entity (TED_OnWatchEnded) for per-entity hooks.
 */
native int TED_Watch(int entity, int domains, int owner = 0);

native bool TED_Unwatch(int watch);

/**
 * Removes every watch belonging to `owner`. Returns how many were removed.
 */
native int TED_UnwatchOwner(int owner);

/**
 * Pauses/resumes a watch (0 = all). Resuming re-baselines, so a pause never produces one giant diff.
 */
native void TED_SetPaused(int watch, bool paused);

/**
 * Lists current watches (owner = -1: all owners). Safe to remove watches inside the callback.
 */
native int TED_ForEachWatch(TEDWatchCallback cb, any data = 0, int owner = -1);

/**
 * Mutes properties of a watch by glob (* and ?), matched case-insensitively against the leaf name
 * and the full path. Prefix with "net:" or "data:" to restrict to one domain. Muting only
 * suppresses TED_OnChange; the noise statistics keep counting.
 */
native bool TED_SetMute(int watch, const char[] pattern, bool mute);
native void TED_ClearMutes(int watch);

/**
 * Reports properties that changed on at least `minRatio` (0.0 - 1.0) of the observed ticks,
 * i.e. the spam candidates. Returns how many were reported.
 */
native int TED_Noise(int watch, float minRatio, TEDNoiseCallback cb, any data = 0);

/**
 * Restarts the noise statistics window of a watch (0 = all), so TED_Noise only reflects what
 * happens from now on.
 */
native void TED_ResetStats(int watch);

/**
 * Manual comparison: TED_Snapshot stores a baseline, TED_Diff reports everything that differs
 * from it through TED_OnChange (phase "Diff", count 0).
 */
native bool TED_Snapshot(int watch);
native bool TED_Diff(int watch);

/**
 * Adds a custom sample point. Call it from your own hooks (for example SDKHook_PostThinkPost)
 * to narrow down in which part of a tick a value changes. The label shows up as the phase.
 */
native void TED_Sample(const char[] label);

/**
 * Selects which built-in sample points are active (TED_PHASE_*). Default: all.
 */
native void TED_SetPhaseMask(int mask);

/**
 * A watched property changed. Delivered once per tick, after the last sample point.
 *
 * @param watch   Watch id.
 * @param owner   The owner passed to TED_Watch (e.g. the client who started it; 0 = server console).
 * @param tick    Server tick on which it was detected.
 * @param phase   Sample point that detected it (see list above).
 * @param entity  Entity index.
 * @param domain  TEDDomain_Net or TEDDomain_Data.
 * @param path    Full property path.
 * @param name    Leaf name.
 * @param oldValue / newValue  Formatted values (floats print the shortest exact form).
 * @param offset  Absolute byte offset.
 * @param count   Total changes of this property since the watch started (0 for TED_Diff).
 */
forward void TED_OnChange(int watch, int owner, int tick, const char[] phase, int entity, int domain, const char[] path, const char[] name, const char[] oldValue, const char[] newValue, int offset, int count);

/**
 * The watched entity no longer exists (or its slot was reused). The watch stays until removed.
 */
forward void TED_OnWatchEnded(int watch, int owner, int entityRef, const char[] classname);

public Extension __ext_tentdev =
{
	name = "tEntDev",
	file = "tentdev.ext",
#if defined AUTOLOAD_EXTENSIONS
	autoload = 1,
#else
	autoload = 0,
#endif
#if defined REQUIRE_EXTENSIONS
	required = 1,
#else
	required = 0,
#endif
};
