This privileged native-browser probe opens real IndexedDB databases for both
the system principal and a local `https://idb.morphos.invalid` content principal.
No network request is made. It creates a store, commits an object and typed array,
closes/reopens the database, verifies the value, and deletes the test database.
The two cases run independently so an early system-principal failure does not
hide the content-principal result.

Register this directory as a disposable chrome content package:

```text
content idbprobe idbprobe/
```

Then set the disposable profile's `toolkit.defaultChromeURI` to
`chrome://idbprobe/content/indexeddb-probe.xul?quit=1`. Omit `quit=1` to keep the
result window open. The optional quit uses normal nsIAppStartup shutdown.

Read `XFER:indexeddb-probe.txt` and the `MORPHOS-IDB:PASS`/`FAIL` title. It also
queries the real profile directory's disk-space API. Open failures report the
web-facing DOMException; IndexedDB can mask an underlying native failure as a
generic UnknownError.

This probe establishes local storage behavior only. An IndexedDB repair does
not itself establish that a remote YouTube attestation request is accepted.
