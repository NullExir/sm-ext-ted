# TED extension (2.0)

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

> ![WARNING]
> LLM (AI) was used to review and write some of the extension's code procceede with caution.

Tested only with **current SourceMod master (1.13) + Metamod:Source 1.12** + l4d2 SDK.
Other SDKs are untested.

Build: `mkdir build && cd build && python3 ../extension/src/configure.py --sdks l4d2 --sm-path ... --mms-path ... --hl2sdk-root ... --hl2sdk-manifest-path ... && ambuild`
Output: `tentdev.ext.2.l4d2.so` -> `addons/sourcemod/extensions/tentdev.ext.2.l4d2.so` (plus an `.autoload` file if wanted).

## What it does

* `descriptors.cpp` flattens **network classes -> netprops** (SendTable tree, absolute offsets,
  arrays expanded) and **datamaps -> fields** (baseMap chain, embedded maps, arrays) into separate,
  cached descriptor tables. Nothing is shared between the two domains.
* `watch.cpp` keeps a raw shadow copy per watched property and compares **bit-exactly** at sample
  points inside every tick (GameFrame pre/post, ProcessUsercmds pre/post, PreClientUpdate, plus any
  label a plugin passes to `TED_Sample`). Each change is tagged with the sample point that detected
  it and delivered once per tick through `TED_OnChange`.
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
* `TED_SetValue` cannot write strings or entity handles.
