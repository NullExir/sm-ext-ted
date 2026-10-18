# TED extension (2.1)

Fork of `tEntDev` with user experience and QOL improvements, this fork has those new features:

**Core**

- Tick based sampling system, instead of the 1s timer interval.
- Reduced the commands from 9 plugins and 20+ commands to 1 plugin and 5 commands.
- Every prop change is tagged with the sample point that detected it, for example `PostThink`.
- Comparison is bit-exact on raw memory, instead of `%.4f` strings, so tiny `float` changes are no longer missed.
- `Strings`, `arrays` and `VectorXY` props are now tracked. Previously they were never read.
- Props sharing an offset no longer overwrite each other, and offset `0` is no longer dropped.
- Events are delivered once per tick through a queue.

**Structure**

- Network classes, netprops and datamaps are kept strictly separate. Datamap support is new, and every line is tagged [NET] or [DATA].
- Diffing moved from Pawn and KeyValues into the C++ extension.
- Nine plugins became one UI plugin plus the extension.
- The extension supports only SM master with Metamod 1.12, and uses AMBuild only.

**UX**

- `sm_ted` opens a hub menu that shows your targets, domains, muted count and output sink.
- Targets can be a single entity, a network class, or a classname. Class targets pick up newly spawned entities automatically.
- Domains can be toggled independently.
- Output goes to the console, chat or a file, and is routed to the client who owns the watch.
- Repeated changes collapse into lines like +N more changes (last v).
- Mutes use globs with an optional net: or data: prefix. You can load them from a file and get noise-based suggestions with sm_ted learn.
- A class browser lists live classes with counts and dumps their properties.
- Manual snap and diff, and set for writing values, are still there.
- An optional EMS HUD summary is off by default. It is server-wide, not per admin, because the HUD props are shared. It uses the 4 slots × 127 characters you described.
- Ability to stop/resume prop watch.

**Entity I/O (2.1, merged from `sm-ext-outputinfo` and `entity_monitor.sp`)**

- One more watch domain, `conn`: every output of an entity is tracked like a property whose value is its
  connection list (count + hash of id stamp, times to fire and delay). `AddOutput`, `DeleteOutput` and
  `OnlyOnce` consumption show up as `[CONN]` changes with the same tick sampling, muting, pausing and noise
  statistics as netprops. The plugin prints the current list under the first change line.
- Dumpers: `TED_DescribeKeys`, `TED_DescribeInputs`, `TED_DescribeOutputs`, `TED_DescribeConnections`
  (callbacks, no per-index natives). `sm_ted keys|inputs|outputs|dump [entity]`, plus a "Dump entity" menu.
- Event watchers, in the plugin, not in the extension: `[OUT]` outputs firing (SDKTools
  `HookSingleEntityOutput`, hooked per watched entity with the real external names) and `[IN]` inputs
  received (DHooks on `CBaseEntity::AcceptInput`, offset from `sdktools.games`). An input fired by an output
  prints the connection id that triggered it, which matches the `id` in the connection dump.
- Channels replace domains: `NET DATA CONN OUT IN`, toggled in the hub menu or with `sm_ted channels`
  (`sm_ted domains` still works). Default is all channels. `in:`, `out:` and `conn:` mute prefixes next to
  `net:` and `data:`; a pattern without prefix applies to every channel.
- `TED_Watch(entity, 0, owner)` creates a watch without properties (ownership and "entity gone" only).
- `TED_DeleteConnection` / `TED_ClearConnections` (`sm_ted outdel`) need `CEventAction::operator delete` in
  `tentdev.games.txt`. Linux only on L4D2; without it the natives throw and everything else works.
- Not ported from outputinfo: `FindOutput` and the typed `GetOutputValue*` getters (the dumps carry the last
  fired value as text), and the per-field getters (`GetOutputTarget` ...), replaced by the callbacks.
  `outputinfo.ext` and `entity_monitor.sp` are no longer needed.

> ![WARNING]
> LLM (AI) was used to review and write some of the extension's code procceede with caution.

Tested only with **current SourceMod master (1.13) + Metamod:Source 1.12** + l4d2 SDK.
Other SDKs are untested.

Plugin dependencies: SourceMod 1.13 `dhooks` extension (only for the `IN` channel; without an `AcceptInput`
offset in `sdktools.games` the channel is switched off and everything else keeps working).

Build: `mkdir build && cd build && python3 ../extension/src/configure.py --sdks l4d2 --sm-path ... --mms-path ... --hl2sdk-root ... --hl2sdk-manifest-path ... && ambuild`
Output: `tentdev.ext.2.l4d2.so` -> `addons/sourcemod/extensions/tentdev.ext.2.l4d2.so` (plus an `.autoload` file if wanted).
Copy `sourcemod/gamedata/tentdev.games.txt` to `addons/sourcemod/gamedata/` (the package script does it).

## What it does

* `descriptors.cpp` flattens **network classes -> netprops** (SendTable tree, absolute offsets,
  arrays expanded) and **datamaps -> fields** (baseMap chain, embedded maps, arrays) into separate,
  cached descriptor tables. Nothing is shared between the two domains.
* `watch.cpp` keeps a raw shadow copy per watched property and compares **bit-exactly** at sample
  points inside every tick (GameFrame pre/post, ProcessUsercmds pre/post, PreClientUpdate, plus any
  label a plugin passes to `TED_Sample`). Each change is tagged with the sample point that detected
  it and delivered once per tick through `TED_OnChange`.
* `io.cpp` carries the entity I/O side: raw `CEventAction` / `CBaseEntityOutput` layouts (same as
  outputinfo), keyvalue / input / output enumeration over the datamap chain, and the connection summary the
  `conn` domain samples.
* Muting only suppresses delivery; per-property change counters and `TED_Noise` keep running.

## Known limits (unverified or deliberate)

* A datamap/netprop changing and reverting *between* two sample points is invisible. Add more
  `TED_Sample` points to narrow windows; exact per-write capture (dirty offsets / hardware
  watchpoints) is not implemented yet.
* Send tables reached through pointer proxies are walked as if embedded; their offsets may be wrong.
* `SendPropExclude` removals declared in derived classes are not applied, so a few props that are
  never actually networked can show up.
* `m_h*` 21-bit props are formatted as entity handles by heuristic.
* Quaternion send props (`DPT_Quaternion`) are skipped: that enum value does not exist in the l4d2 SDK.
* `TED_SetValue` cannot write strings or entity handles, and cannot write connection lists.
* `[OUT]` and `[IN]` are events caught when they happen, not tick sampled: they print immediately, while
  property changes of the same tick are delivered at the end of the tick.
* `[OUT]` / `[IN]` hooks stay on an entity until it dies, even after it is unwatched (events are filtered per
  client). They are not part of `learn` / noise statistics.
* The last value of an input is read from the `variant_t` by offset (12 byte union, handle at 12, type at
  16): verify entity valued inputs in game.
