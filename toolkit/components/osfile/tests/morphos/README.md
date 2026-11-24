# MorphOS shutdown regression

Register this directory in a disposable packaged browser's `chrome.manifest`:

```
content shutdownreview review/
```

Copy `shutdown.xul` and `error-worker.js` into its `review/` directory. In a fresh
writable profile, set `toolkit.defaultChromeURI` to
`chrome://shutdownreview/content/shutdown.xul`, `shutdown.review.mode` to the
selected JIT mode (0/1/2), `shutdown.review.run` to a run number,
`shutdown.review.reopen` to false, and `browser.dom.window.dump.enabled` to true.
On the second launch with the same profile, set `shutdown.review.reopen=true`;
the fixture checks the previous clean checkpoint and compressed shutdown data.

Launch synchronously from an AmigaDOS script, with the usual PF_NOJIT/PF_JIT
process override. After the browser command returns, record `$RC` to a separate
file. A passing report contains both `before` and `shutdown` checks and
`PASS profile-before-change drained`; the actual browser must then return zero
to its caller, without an abort or guest trap. Reopen the same profile and
confirm its compressed files and sessionCheckpoints.json survived normal exit.
A hidden browser window disappearing alone does not prove successful exit.

The fixture checks plain worker Error rejection plus the next request, preserves
typed OS.File errno/path errors, and round-trips compressed atomic create and
replacement before and during profile-before-change. It requests normal
`eAttemptQuit` and leaves all production shutdown barriers/timeouts intact.
`toolkit.osfile.log=true` enables existing request-id logs for diagnosis.

Run `node check-shutdown-details.js` from this directory to check the actual
shutdown-detail formatter without starting XPCOM. It verifies operation times,
repeated reports, and preservation of the scheduler's numeric timestamps.
