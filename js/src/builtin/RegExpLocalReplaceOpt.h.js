// Function template for the following functions:
//   * RegExpLocalReplaceOpt
//   * RegExpLocalReplaceOptFunc
//   * RegExpLocalReplaceOptSubst
// Define the following macro and include this file to declare function:
//   * FUNC_NAME     -- function name (required)
//       e.g.
//         #define FUNC_NAME RegExpLocalReplaceOpt
// Define the following macro (without value) to switch the code:
//   * SUBSTITUTION     -- replaceValue is a string with "$"
//   * FUNCTIONAL       -- replaceValue is a function
//   * neither of above -- replaceValue is a string without "$"

// ES 2017 draft 6390c2f1b34b309895d31d8c0512eac8660a0210 21.2.5.8
// steps 11.a-16.
// Optimized path for @@replace with the following conditions:
//   * global flag is false
function FUNC_NAME(rx, S, lengthS, replaceValue
#ifdef SUBSTITUTION
                   , firstDollarIndex
#endif
                  )
{
    // IsRegExpMethodOptimizable ensures rx.lastIndex is a data property.
    var rawLastIndex = rx.lastIndex;
    var flags = UnsafeGetInt32FromReservedSlot(rx, REGEXP_FLAGS_SLOT);
    var globalOrSticky = !!(flags & (REGEXP_GLOBAL_FLAG | REGEXP_STICKY_FLAG));
    var lastIndex = 0;
    if (globalOrSticky || typeof rawLastIndex !== "number") {
        // 21.2.5.2.2 RegExpBuiltinExec, step 4.
        lastIndex = ToLength(rawLastIndex);

        // Side-effects in step 4 can recompile the RegExp.
        flags = UnsafeGetInt32FromReservedSlot(rx, REGEXP_FLAGS_SLOT);
        globalOrSticky = !!(flags & (REGEXP_GLOBAL_FLAG | REGEXP_STICKY_FLAG));
    }

    if (globalOrSticky) {
        // 21.2.5.2.2 RegExpBuiltinExec, step 12.a.
        if (lastIndex > lengthS) {
            rx.lastIndex = 0;

            // Steps 12-16.
            return S;
        }
    } else {
        // 21.2.5.2.2 RegExpBuiltinExec, step 8.
        lastIndex = 0;
    }

    // Step 11.a.
    var position, nextSourcePosition;
#if !defined(FUNCTIONAL) && !defined(SUBSTITUTION)
    if (lengthS < 0x7fff) {
        // A literal replacement needs only the bounds of the match.
        var bounds = RegExpSearcher(rx, S, lastIndex);
        position = bounds === -1 ? -1 : bounds & 0x7fff;
        nextSourcePosition = (bounds >> 15) & 0x7fff;
    } else
#endif
    {
        var result = RegExpMatcher(rx, S, lastIndex);
        position = result === null ? -1 : result.index;
        if (result !== null) {
            var matched = result[0];
            nextSourcePosition = position + matched.length;
        }
    }

    // Step 11.b.
    if (position === -1) {
        // 21.2.5.2.2 RegExpBuiltinExec, steps 12.a.i, 12.c.i.
        if (globalOrSticky)
            rx.lastIndex = 0;

        // Steps 12-16.
        return S;
    }

    // Steps 11.c, 12-13 (skipped).

#if defined(FUNCTIONAL)
    // Steps 14.a-b.
    var nCaptures = std_Math_max(result.length - 1, 0);
#endif

    // 21.2.5.2.2 RegExpBuiltinExec, step 15.
    if (globalOrSticky)
       rx.lastIndex = nextSourcePosition;

    var replacement;
    // Steps g-j.
#if defined(FUNCTIONAL)
    replacement = RegExpGetComplexReplacement(result, matched, S, position,
                                              nCaptures, replaceValue,
                                              true, -1);
#elif defined(SUBSTITUTION)
    // Step l.i
    var namedCaptures = result.groups;
    if (namedCaptures !== undefined) {
        namedCaptures = ToObject(namedCaptures);
    }
    // Step l.ii
    replacement = RegExpGetSubstitution(result, S, position, replaceValue, firstDollarIndex, namedCaptures);
#else
    replacement = replaceValue;
#endif

    // Step 14.m.ii.
    var accumulatedResult = Substring(S, 0, position) + replacement;

    // Step 15.
    if (nextSourcePosition >= lengthS)
        return accumulatedResult;

    // Step 16.
    return accumulatedResult + Substring(S, nextSourcePosition, lengthS - nextSourcePosition);
}
