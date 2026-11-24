# Content-script bytecode cache

## Context

YouTube's external JavaScript is reparsed after warm HTTP-cache loads. This tree already has SpiderMonkey transcoding, incremental encoding, off-thread decoding, and cache2 alternate-data streams, but `dom/script` never connects them. Reuse Firefox 60's content-bytecode-cache design; do not add a separate URL cache or YouTube-specific rules.

## Changes

1. Add the standard `dom.script_loader.bytecode_cache.enabled` and `.strategy` preferences and the build-ID-tagged alternate-data MIME type through `nsContentUtils` and `modules/libpref/init/all.js`.
2. Extend `ScriptLoadRequest` with source/bytecode state, bytecode storage, SRI offset, and its cache-info channel. Request bytecode only for external classic scripts; modules keep the existing source path.
3. Extend `ScriptLoadHandler` to distinguish alternate data from source, retain SRI summaries, and restart from source when cached data or its SRI metadata is invalid. Preserve ordinary HTTP revalidation and SRI checks.
4. In `ScriptLoader`, decode cached scripts with the same compile options, using existing off-thread support where eligible. On source loads, use existing `ExecutionContext::SetEncodeBytecode`, queue scripts after execution, and finish encoding at document idle. Store the SRI summary followed by bytecode through `nsICacheInfoChannel::OpenAlternativeOutputStream`.
5. Release script/channel references after encoding or document destruction. Omit upstream telemetry; expose loader transition events only behind the existing `dom.expose_test_interfaces` preference for native regression tests.

## Tests first

Add one focused script-loader test based on the existing browser test conventions. It must show source compilation and a save on the first eligible load, bytecode reuse on a later load, and source fallback for malformed cached data. Cover SRI through the existing verifier tests rather than weakening those checks.

## Verification

- Run the focused host test and existing script-loader/SRI tests.
- Build the normal MorphOS JIT target and the NoJIT target if shared code changes affect both.
- On a preserved test profile, load a deterministic local multi-script fixture twice: confirm saved bytecode, second-load decode hits, identical DOM/results, and normal exit.
- Corrupt the alternate data and confirm source fallback.
- Repeat against YouTube with a preserved profile. Record elapsed time and cache hit/miss evidence; do not claim a ratio from network/server-variable runs alone.

## Assumptions

- The approved scope is external classic scripts only; inline scripts and modules are unchanged.
- Default strategy remains Firefox's fetch-count heuristic, with eager mode available for deterministic tests.
- Old cache backends without alternate-data support fall back to normal source compilation.


## Verified repair checkpoint (2026-10-30)

The original integration required correctness repairs; native evidence is in
`dev/notes/bytecode-cache-repair-2026-10-30/` at the workspace root. Final JIT
R22 and matched-NONE R23 each pass all ten browser regression groups with
browser and VM return code zero. R22 also passes the focused XDR truncation
and compile-options tests. A targeted failed-download regression is red on
preceding r9 and green in both final r10 builds. The suite includes SRI,
muted errors, malformed/truncated replacement, >256 KiB XDR, async/defer,
off-thread decode/cancellation, relative import and forced GC. Builds,
standard package stages and source whitespace checks pass. Full upstream
mochitest/gtest execution, fresh X5000 runtime, YouTube playback and browser
speed ratios have not been established by this repair. All changes remain
uncommitted for review.
