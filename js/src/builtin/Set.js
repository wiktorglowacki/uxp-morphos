/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// ES2017 draft rev 0e10c9f29fca1385980c08a7d5e7bb3eb775e2e4
// 23.2.1.1 Set, steps 6-8
function SetConstructorInit(iterable) {
    var set = this;

    // Step 6.a.
    var adder = set.add;

    // Step 6.b.
    if (!IsCallable(adder))
        ThrowTypeError(JSMSG_NOT_FUNCTION, typeof adder);

    // Steps 6.c-8.
    for (var nextValue of allowContentIter(iterable))
        callContentFunction(adder, set, nextValue);
}

/* ES6 20121122 draft 15.16.4.6. */
function SetForEach(callbackfn, thisArg = undefined) {
    /* Step 1-2. */
    var S = this;
    if (!IsObject(S))
        ThrowTypeError(JSMSG_INCOMPATIBLE_PROTO, "Set", "forEach", typeof S);

    /* Step 3-4. */
    try {
        callFunction(std_Set_has, S);
    } catch (e) {
        // has will throw on non-Set objects, throw our own error in that case.
        ThrowTypeError(JSMSG_INCOMPATIBLE_PROTO, "Set", "forEach", typeof S);
    }

    /* Step 5-6. */
    if (!IsCallable(callbackfn))
        ThrowTypeError(JSMSG_NOT_FUNCTION, DecompileArg(0, callbackfn));

    /* Step 7-8. */
    var values = callFunction(std_Set_iterator, S);
    while (true) {
        var result = callFunction(SetIteratorNext, values);
        if (result.done)
            break;
        var value = result.value;
        callContentFunction(callbackfn, thisArg, value, value, S);
    }
}

// ES6 final draft 23.2.2.2.
function SetSpecies() {
    // Step 1.
    return this;
}
_SetCanonicalName(SetSpecies, "get [Symbol.species]");


var setIteratorTemp = { setIterationResult : null };

function SetIteratorNext() {
    // Step 1.
    var O = this;

    // Steps 2-3.
    if (!IsObject(O) || (O = GuardToSetIterator(O)) === null)
        return callFunction(CallSetIteratorMethodIfWrapped, this, "SetIteratorNext");

    // Steps 4-5 (implemented in _GetNextSetEntryForIterator).
    // Steps 8-9 (omitted).

    var setIterationResult = setIteratorTemp.setIterationResult;
    if (!setIterationResult) {
        setIterationResult = setIteratorTemp.setIterationResult = _CreateSetIterationResult();
    }

    var retVal = {value: undefined, done: true};

    // Steps 10.a, 11.
    var done = _GetNextSetEntryForIterator(O, setIterationResult);
    if (!done) {
        // Steps 10.b-c (omitted).

        // Step 6.
        var itemKind = UnsafeGetInt32FromReservedSlot(O, ITERATOR_SLOT_ITEM_KIND);

        var result;
        if (itemKind === ITEM_KIND_VALUE) {
            // Step 10.d.i.
            result = setIterationResult[0];
        } else {
            // Step 10.d.ii.
            assert(itemKind === ITEM_KIND_KEY_AND_VALUE, itemKind);
            result = [setIterationResult[0], setIterationResult[0]];
        }

        setIterationResult[0] = null;
        retVal.value = result;
        retVal.done = false;
    }

    // Steps 7, 10.d, 12.
    return retVal;
}

function RequireSetObject(S, methodName) {
    if (!IsObject(S))
        ThrowTypeError(JSMSG_INCOMPATIBLE_PROTO, "Set", methodName, typeof S);
    try {
        callFunction(std_Set_size, S);
    } catch (e) {
        ThrowTypeError(JSMSG_INCOMPATIBLE_PROTO, "Set", methodName, typeof S);
    }
}

function GetSetRecord(obj) {
    if (!IsObject(obj))
        ThrowTypeError(JSMSG_NOT_NONNULL_OBJECT, obj === null ? "null" : typeof obj);

    var rawSize = obj.size;
    var numSize = ToNumber(rawSize);
    if (Number_isNaN(numSize))
        ThrowTypeError(JSMSG_UNEXPECTED_TYPE, "size", "NaN");

    var intSize = ToInteger(numSize);
    if (intSize < 0)
        ThrowRangeError(JSMSG_SET_SIZE_NEGATIVE);

    var has = obj.has;
    if (!IsCallable(has))
        ThrowTypeError(JSMSG_NOT_FUNCTION, typeof has);

    var keys = obj.keys;
    if (!IsCallable(keys))
        ThrowTypeError(JSMSG_NOT_FUNCTION, typeof keys);

    return { set: obj, size: intSize, has: has, keys: keys };
}

function GetKeysIterator(otherRec) {
    var iterator = callContentFunction(otherRec.keys, otherRec.set);
    if (!IsObject(iterator))
        ThrowTypeError(JSMSG_NOT_NONNULL_OBJECT, iterator === null ? "null" : typeof iterator);

    var nextMethod = iterator.next;
    return { iterator: iterator, nextMethod: nextMethod };
}

function SetIteratorStep(iterRec) {
    var result = callContentFunction(iterRec.nextMethod, iterRec.iterator);
    if (!IsObject(result))
        ThrowTypeError(JSMSG_ITER_METHOD_RETURNED_PRIMITIVE, "next");
    return result;
}

function SetIteratorClose(iterator) {
    var returnMethod = GetMethod(iterator, "return");
    if (returnMethod === undefined)
        return;

    var innerResult = callContentFunction(returnMethod, iterator);
    if (!IsObject(innerResult))
        ThrowTypeError(JSMSG_ITER_METHOD_RETURNED_PRIMITIVE, "return");
}

function CopySet(O) {
    var result = std_Set_create();
    var iter = callFunction(std_Set_iterator, O);
    while (true) {
        var step = callFunction(SetIteratorNext, iter);
        if (step.done)
            break;
        callFunction(std_Set_add, result, step.value);
    }
    return result;
}

// ES2025 Set.prototype.union ( other )
function SetUnion(other) {
    var O = this;
    RequireSetObject(O, "union");

    var otherRec = GetSetRecord(other);
    var keysIter = GetKeysIterator(otherRec);
    var result = CopySet(O);

    while (true) {
        var step = SetIteratorStep(keysIter);
        if (step.done)
            break;
        callFunction(std_Set_add, result, step.value);
    }

    return result;
}

// ES2025 Set.prototype.intersection ( other )
function SetIntersection(other) {
    var O = this;
    RequireSetObject(O, "intersection");

    var otherRec = GetSetRecord(other);
    var result = std_Set_create();
    var thisSize = callFunction(std_Set_size, O);

    if (thisSize <= otherRec.size) {
        var iter = callFunction(std_Set_iterator, O);
        while (true) {
            var step = callFunction(SetIteratorNext, iter);
            if (step.done)
                break;
            var e = step.value;
            if (callContentFunction(otherRec.has, otherRec.set, e))
                callFunction(std_Set_add, result, e);
        }
    } else {
        var keysIter = GetKeysIterator(otherRec);
        while (true) {
            var step = SetIteratorStep(keysIter);
            if (step.done)
                break;
            var e = step.value;
            if (callFunction(std_Set_has, O, e))
                callFunction(std_Set_add, result, e);
        }
    }

    return result;
}

// ES2025 Set.prototype.difference ( other )
function SetDifference(other) {
    var O = this;
    RequireSetObject(O, "difference");

    var otherRec = GetSetRecord(other);
    var result = CopySet(O);
    var thisSize = callFunction(std_Set_size, O);

    if (thisSize <= otherRec.size) {
        var iter = callFunction(std_Set_iterator, result);
        while (true) {
            var step = callFunction(SetIteratorNext, iter);
            if (step.done)
                break;
            var e = step.value;
            if (callContentFunction(otherRec.has, otherRec.set, e))
                callFunction(std_Set_delete, result, e);
        }
    } else {
        var keysIter = GetKeysIterator(otherRec);
        while (true) {
            var step = SetIteratorStep(keysIter);
            if (step.done)
                break;
            callFunction(std_Set_delete, result, step.value);
        }
    }

    return result;
}

// ES2025 Set.prototype.symmetricDifference ( other )
function SetSymmetricDifference(other) {
    var O = this;
    RequireSetObject(O, "symmetricDifference");

    var otherRec = GetSetRecord(other);
    var keysIter = GetKeysIterator(otherRec);
    var result = CopySet(O);

    while (true) {
        var step = SetIteratorStep(keysIter);
        if (step.done)
            break;
        var nextValue = step.value;
        var inResult = callFunction(std_Set_has, result, nextValue);
        if (callFunction(std_Set_has, O, nextValue)) {
            if (inResult)
                callFunction(std_Set_delete, result, nextValue);
        } else {
            if (!inResult)
                callFunction(std_Set_add, result, nextValue);
        }
    }

    return result;
}

// ES2025 Set.prototype.isSubsetOf ( other )
function SetIsSubsetOf(other) {
    var O = this;
    RequireSetObject(O, "isSubsetOf");

    var otherRec = GetSetRecord(other);
    var thisSize = callFunction(std_Set_size, O);
    if (thisSize > otherRec.size)
        return false;

    var iter = callFunction(std_Set_iterator, O);
    while (true) {
        var step = callFunction(SetIteratorNext, iter);
        if (step.done)
            break;
        if (!callContentFunction(otherRec.has, otherRec.set, step.value))
            return false;
    }

    return true;
}

// ES2025 Set.prototype.isSupersetOf ( other )
function SetIsSupersetOf(other) {
    var O = this;
    RequireSetObject(O, "isSupersetOf");

    var otherRec = GetSetRecord(other);
    var thisSize = callFunction(std_Set_size, O);
    if (thisSize < otherRec.size)
        return false;

    var keysIter = GetKeysIterator(otherRec);
    while (true) {
        var step = SetIteratorStep(keysIter);
        if (step.done)
            break;
        if (!callFunction(std_Set_has, O, step.value)) {
            SetIteratorClose(keysIter.iterator);
            return false;
        }
    }

    return true;
}

// ES2025 Set.prototype.isDisjointFrom ( other )
function SetIsDisjointFrom(other) {
    var O = this;
    RequireSetObject(O, "isDisjointFrom");

    var otherRec = GetSetRecord(other);
    var thisSize = callFunction(std_Set_size, O);

    if (thisSize <= otherRec.size) {
        var iter = callFunction(std_Set_iterator, O);
        while (true) {
            var step = callFunction(SetIteratorNext, iter);
            if (step.done)
                break;
            if (callContentFunction(otherRec.has, otherRec.set, step.value))
                return false;
        }
    } else {
        var keysIter = GetKeysIterator(otherRec);
        while (true) {
            var step = SetIteratorStep(keysIter);
            if (step.done)
                break;
            if (callFunction(std_Set_has, O, step.value)) {
                SetIteratorClose(keysIter.iterator);
                return false;
            }
        }
    }

    return true;
}
