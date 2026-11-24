# MorphOS persistent profile regression

Run the host source check with `python3 test_default_profile_root.py`.

For the native test, copy this directory to a disposable browser installation
on a writable volume and register a temporary chrome package:

```
content profileprobe profileprobe/
```

Set the staged browser's default `toolkit.defaultChromeURI` to
`chrome://profileprobe/content/persistent-profile.xul?mode=default&expect=1&quit=1`
and launch the browser **without `-profile`** and without `XRE_PROFILE_PATH`.
Use an isolated install with no `PROGDIR:Profiles/profiles.ini` and no legacy
registry under its test HOME. This should create `PROGDIR:Profiles/profiles.ini`
and a salted default child containing `prefs.js`, SQLite databases, and cache.

Quit normally, retain the same disk image, change only the staged test URI's
`expect=1` to `expect=2`, and launch again without `-profile`. Generation 2 proves
that both the preference and committed SQLite value survived process restart.
The fixture logs `MORPHOS-PERSISTENT-PROFILE PASS` and requests ordinary quit;
the driver must separately verify actual process return and persistence across
the requested VM/disk restart.

Then launch with `-profile <another persistent test path>` and use
`?mode=explicit&path=<URI-encoded-native-path>&expect=1&quit=1`. The fixture
checks that `ProfD`, `ProfLD`, `prefs.js`, and the database follow that explicit
path. `mode=legacy` with an expected native `path` can also verify a selected
profile from an existing legacy registry; it does not require legacy cache and
profile directories to coincide.

The test uses actual nsIFile providers, native/file-URI round trips, and
mozStorage's `openDatabaseWithFileURL`, preserving its database and preference
for the second launch. It never moves or deletes user data. Use disposable
paths only. It does not modify the existing RAM: browser/YouTube harnesses.

Production policy: new defaults use PROGDIR:Profiles for both registry/app-data
and local/cache roots. If that registry is absent and the old HOME-derived
registry is a genuine file, the existing registry and its original profile/cache
locations remain selected. A new native registry takes precedence. Explicit
profile arguments and restart environment selections still use the existing
selection path. Default creation on a read-only installation fails normally;
there is no automatic RAM: or alternate-volume fallback.
