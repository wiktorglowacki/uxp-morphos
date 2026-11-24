// Key arrays are filled directly; integer-to-string conversion can allocate.
function checkKeys() {
    var object = Object.create({inherited: true});
    var expected = [];
    for (var i = 1000; i < 3000; i++) {
        object[i] = i;
        expected.push(String(i));
    }
    object.name = true;
    expected.push("name");
    Object.defineProperty(object, "hidden", {value: true});
    var symbol = Symbol("key");
    object[symbol] = true;

    assertEq(Object.keys(object).join(), expected.join());
    var names = Object.getOwnPropertyNames(object);
    assertEq(names.join(), expected.concat("hidden").join());
    var all = Reflect.ownKeys(object);
    assertEq(all.length, names.length + 1);
    assertEq(all[all.length - 1], symbol);
    assertEq(Object.getOwnPropertySymbols(object)[0], symbol);
    var assigned = Object.assign({}, object);
    assertEq(assigned[symbol], true);
    assertEq(Object.keys(assigned).join(), expected.join());
    var changing = {
        get first() { delete this.second; this.third = 3; return 1; },
        second: 2
    };
    assertEq(Object.keys(Object.assign({}, changing)).join(), "first");

    var proxy = new Proxy(object, {
        ownKeys: function() { return [symbol, "name", "hidden"]; },
        get: function() { throw new Error("must not read values"); }
    });
    assertEq(Object.keys(proxy).join(), "name");
    var proxyKeys = Reflect.ownKeys(proxy);
    assertEq(proxyKeys[0], symbol);
    assertEq(proxyKeys[1], "name");
    assertEq(proxyKeys[2], "hidden");

    delete object.name;
    gc();
    assertEq(names[names.length - 2], "name");
    assertEq(all[all.length - 1], symbol);
    assertEq(Object.keys({}).length, 0);
    assertEq(Object.getOwnPropertySymbols({name: 1}).length, 0);
}

checkKeys();
