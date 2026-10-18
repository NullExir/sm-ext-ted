## [2.1.0] - 2026-10-18

### Features

- *(core)* [**breaking**] Track entity connections, keyvalues, and I/O

In addition to dumping, monitoring, and watching entity's netprops, and datamaps at runtime, now including entity's connections, keyvalues, and I/O.

#### Extension

  - Add conn watch domain: output connection lists tracked like
    properties (count + hash), so AddOutput/DeleteOutput/OnlyOnce show
    up as changes on the existing tick-sliced sampling
  - Add New natives: TED_DescribeKeys/Inputs/Outputs/Connections,
    TED_DeleteConnection/ClearConnections, TED_GetFieldTypeName/Kind

#### Plugin

  - Channels NET/DATA/CONN/OUT/IN replace domains
  - Add Hook entity Output via HookSingleEntityOutput.
  - Add Hook entity Input via DHooks on AcceptInput.
    both with coalescing and in:/out:/conn: mute prefixes
  - New command ssm_ted keys|inputs|outputs|dump|outdel and a Dump entity menu

### Refactor

- *(core)* Restructure directory layout
- *(core)* Rewrite extension and plugins

add(menu): Add new menu for the netprops and datamaps
