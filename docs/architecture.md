# Architecture Overview

```mermaid
graph TD
    DOS["AmigaDOS packets"] --> H["Handler<br/>platform/amiga (OS3, OS4, AROS)"]
    TOOLS["Host tools and tests<br/>tools/img*, tests/"] --> API
    H --> API["Public API and mount engine<br/>core/mount.c: probing, namefix, directory cache"]
    API --> SES["Session and TOC discovery<br/>core/session.c"]
    API --> BE["Backends<br/>ISO 9660, Rock Ridge, Joliet, UDF, HFS, HFS+, CDDA"]
    BE --> CACHE["Block cache<br/>core/cache_block.c"]
    BE -->|"CDDA audio, CD-TEXT"| MEDIA
    SES --> MEDIA
    CACHE --> MEDIA["Media interface<br/>odfs_media_t"]
    MEDIA --> AMEDIA["Amiga device I/O<br/>TD64, NSD, HD_SCSICMD"]
    MEDIA --> HMEDIA["Image files<br/>platform/host/file_media.c (.iso, .cue/.bin)"]
```

Only the handler and the Amiga device I/O are Amiga code. Everything from
the public API down to `odfs_media_t` is portable C that builds on the host,
so the unit, golden, malformed-image and fuzz tests exercise the same parser
and cache code the handler runs, against image files instead of a drive.

## Layers

### A. AmigaDOS Handler Frontend
- Packet dispatch, mount lifecycle, locks, file handles
- Translation from internal node model to AmigaDOS structures
- Kept as small and policy-light as practical

### B. Core Common Layer
- Internal node model (`odfs_node_t`)
- Path resolution
- Cache manager coordination
- Error mapping, memory policy helpers
- Configuration/profile support

### C. Device / Media Access Layer
- Sector reads via `odfs_media_t` vtable
- Media geometry, session/TOC discovery
- Block size abstraction, retry policy
- Isolates hardware from parser logic

### D. Parser Backends
Pluggable readers implementing `odfs_backend_ops_t`:
- iso9660, rock_ridge, joliet
- udf, hfs, hfsplus
- cdda, multisession

For HFS-family media, the current frontend contract is data-fork-only.
Resource forks and Finder metadata are intentionally not surfaced through the
AmigaDOS view.

### E. Auxiliary Services
- Logging (`odfs_log`)
- Charset conversion
- Cache statistics
- Debug tracing

## Internal Object Model

All backends produce `odfs_node_t` entries. The handler frontend never needs to know which backend produced a node.

## Format Precedence

### ISO-Family Hybrids

Priority, highest first:

1. Rock Ridge
2. Joliet
3. Plain ISO 9660

The ISO9660 backend is probed first because Rock Ridge detection happens during ISO-family mount evaluation. If Rock Ridge is present, it wins. If not, Joliet is preferred over plain ISO 9660 unless Joliet has been disabled.

### Bridge Discs (ISO + UDF)

- Default policy: prefer ISO-family content, including Rock Ridge or Joliet when available
- `prefer_udf`: prefer UDF instead
- `force_backend`: force a specific backend

### Hybrid HFS/ISO Discs

- Default policy: prefer ISO-family content over HFS+ and HFS
- `prefer_hfs`: prefer HFS+ or HFS instead

### HFS-Family Limits

- HFS and HFS+ expose data forks only
- Some classic Mac media may therefore lose resource-fork content in the
  AmigaDOS view

### Mount Options That Affect Selection

- `force_backend`: force a specific backend
- `force_session`: force a specific session number
- `disable_rr`: disable Rock Ridge
- `disable_joliet`: disable Joliet
- `prefer_udf`: prefer UDF on bridge discs
- `prefer_hfs`: prefer HFS+ or HFS on hybrid discs
