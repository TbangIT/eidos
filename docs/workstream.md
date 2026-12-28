# Seamless Overworld — Multi-Agent Workstream Plan

## Disjoint File Ownership Matrix

| Workstream | Owner Role | Owned Paths (Exclusive Write Scope) | Dependencies |
|---|---|---|---|
| **WS-1: World Graph & Data Generator** | Data & Graph Engineer | `tools/gen_world_graph.py`, `sdk/world_graph.{h,c}`, `sdk/world_graph_data.inc` | `docs/contracts.md` |
| **WS-2: Sub-Chunk GPU World Streamer** | Graphics & World Engine Engineer | `engine/world/seamless_world.{h,c}`, `engine/world/subchunk.{h,c}`, `cmake/world_sources.cmake` | `docs/contracts.md`, `sdk/world_graph.h` |
| **WS-3: Portal Handoff, Collision & Overlay Hooks** | Gameplay & Overlay Engineer | `sdk/world_portal.{h,c}`, `sdk/world_collision.{h,c}`, `sdk/map_edges.c`, `stubs/ov/patch_ov020_event_mapchange.c`, `stubs/ov/patch_ov021_fieldmap_draw.c`, `stubs/ov/patch_ov021_field_event_check.c`, `CMakeLists.txt`, `tools/patch_originals.tsv` | WS-1, WS-2 |
| **WS-4: Unit Tests & Visual Verification Harness** | Verification & QA Engineer | `tests/test_seamless_world.c`, `tests/verify_driftveil_seamless.sh` | WS-1, WS-2, WS-3 |

## Execution Waves
1. **Wave 0 (Baseline — In Progress)**: Complete clean upstream `build64` and capture baseline Driftveil Drawbridge GPU screenshot.
2. **Wave 1 (Parallel)**: Launch **WS-1** (Graph + Python extractor for Driftveil + all Unova bridges & gates) and **WS-2** (Sub-Chunk GPU World Streamer building on `BmapScene`).
3. **Wave 2 (Integration)**: Launch **WS-3** (Portal handoff, seam collision patcher, `map_edges.c` integration, minimal overlay hooks, `CMakeLists.txt` wiring).
4. **Wave 3 (Verification & Visual Inspection)**: Build `build64`, run **WS-4** unit tests + headless GPU walkthrough of Driftveil City → Driftveil Drawbridge → Route 5, inspect rendered BMP frames, diagnose and fix any visual/seam/alignment issues until pixel-clean.
5. **Wave 4 (Scale-out)**: Enable and verify the remaining 4 bridges (Marvelous, Tubeline, Village, Skyarrow) and Route-City gates case-by-case using the exact same `WorldPortal` graph and visual harness.
