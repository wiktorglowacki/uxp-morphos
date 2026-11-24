// |jit-test| --ion-eager; --ion-offthread-compile=off
// Bug 1398507 (test written for BlueFox): Ion compilation of a loop that
// hits OOM in alias analysis must fail cleanly, not crash.
if (!('oomTest' in this))
    quit();
oomTest(() => Function("var s = 0; for (var i = 0; i < 10; i++) s += i; return s;")());
