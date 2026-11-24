/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "jsfriendapi.h"
#include "jsscript.h"
#include "jsstr.h"

#include "jsapi-tests/tests.h"

#include "gc/GCInternals.h"
#include "js/OffThreadScriptCompilation.h"
#include "threading/LockGuard.h"
#include "vm/HelperThreads.h"
#include "vm/Monitor.h"
#include "vm/MutexIDs.h"
#include "vm/RegExpObject.h"
#include "vm/Xdr.h"

#include "jsscriptinlines.h"

static bool
GetBuildId(JS::BuildIdCharVector* buildId)
{
    const char buildid[] = "testXDR";
    return buildId->append(buildid, sizeof(buildid));
}

static JSScript*
FreezeThaw(JSContext* cx, JS::HandleScript script)
{
    JS::SetBuildIdOp(cx, GetBuildId);

    // freeze
    JS::TranscodeBuffer buffer;
    JS::TranscodeResult rs = JS::EncodeScript(cx, buffer, script);
    if (rs != JS::TranscodeResult_Ok)
        return nullptr;

    // thaw
    JS::RootedScript script2(cx);
    rs = JS::DecodeScript(cx, buffer, &script2);
    if (rs != JS::TranscodeResult_Ok)
        return nullptr;
    return script2;
}

enum TestCase {
    TEST_FIRST,
    TEST_SCRIPT = TEST_FIRST,
    TEST_FUNCTION,
    TEST_SERIALIZED_FUNCTION,
    TEST_END
};

BEGIN_TEST(testXDR_bug506491)
{
    const char* s =
        "function makeClosure(s, name, value) {\n"
        "    eval(s);\n"
        "    Math.sin(value);\n"
        "    let n = name, v = value;\n"
        "    return function () { return String(v); };\n"
        "}\n"
        "var f = makeClosure('0;', 'status', 'ok');\n";

    // compile
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, s, strlen(s), options, &script));
    CHECK(script);

    script = FreezeThaw(cx, script);
    CHECK(script);

    // execute
    JS::RootedValue v2(cx);
    CHECK(JS_ExecuteScript(cx, script, &v2));

    // try to break the Block object that is the parent of f
    JS_GC(cx);

    // confirm
    EVAL("f() === 'ok';\n", &v2);
    JS::RootedValue trueval(cx, JS::TrueValue());
    CHECK_SAME(v2, trueval);
    return true;
}
END_TEST(testXDR_bug506491)

BEGIN_TEST(testXDR_bug516827)
{
    // compile an empty script
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, "", 0, options, &script));
    CHECK(script);

    script = FreezeThaw(cx, script);
    CHECK(script);

    // execute with null result meaning no result wanted
    CHECK(JS_ExecuteScript(cx, script));
    return true;
}
END_TEST(testXDR_bug516827)

BEGIN_TEST(testXDR_truncatedBuffer)
{
    JS::SetBuildIdOp(cx, GetBuildId);

    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, "let answer = 42;", 16, options, &script));

    JS::TranscodeBuffer encoded;
    CHECK(JS::EncodeScript(cx, encoded, script) == JS::TranscodeResult_Ok);
    CHECK(!encoded.empty());

    for (size_t length = 0; length < encoded.length(); length++) {
        JS::TranscodeBuffer truncated;
        CHECK(truncated.append(encoded.begin(), length));
        JS::RootedScript decoded(cx);
        JS::TranscodeResult result = JS::DecodeScript(cx, truncated, &decoded);
        CHECK(result != JS::TranscodeResult_Ok);
        CHECK(!decoded);
        if (JS_IsExceptionPending(cx))
            JS_ClearPendingException(cx);
    }

    return true;
}
END_TEST(testXDR_truncatedBuffer)

BEGIN_TEST(testXDR_decodeCompileOptions)
{
    JS::SetBuildIdOp(cx, GetBuildId);

    const char source[] = "function nested() { return 1; } nested();";
    JS::CompileOptions encodeOptions(cx);
    encodeOptions.setFileAndLine(__FILE__, __LINE__)
                 .setNoScriptRval(true)
                 .setCanLazilyParse(false)
                 .setMutedErrors(false);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), encodeOptions, &script));
    CHECK(script->hasObjects());
    CHECK(script->objects()->length > 0);

    JS::TranscodeBuffer encoded;
    CHECK(JS::EncodeScript(cx, encoded, script) == JS::TranscodeResult_Ok);

    JS::CompileOptions decodeOptions(cx);
    decodeOptions.setFileAndLine("decoded.js", 1)
                 .setNoScriptRval(true)
                 .setMutedErrors(true);
    JS::RootedScript decoded(cx);
    CHECK(JS::DecodeScript(cx, decodeOptions, encoded, &decoded) ==
          JS::TranscodeResult_Ok);
    CHECK(JS_ScriptHasMutedErrors(decoded));

    decodeOptions.setNoScriptRval(false);
    decoded = nullptr;
    CHECK(JS::DecodeScript(cx, decodeOptions, encoded, &decoded) ==
          JS::TranscodeResult_Failure_WrongCompileOption);
    CHECK(!decoded);

    return true;
}
END_TEST(testXDR_decodeCompileOptions)

BEGIN_TEST(testXDR_decodeRunOnceMismatchFalseToTrue)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setIsRunOnce(false);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, "42;", 3, options, &script));
    JS::TranscodeBuffer encoded;
    CHECK(JS::EncodeScript(cx, encoded, script) == JS::TranscodeResult_Ok);

    options.setIsRunOnce(true);
    JS::RootedScript decoded(cx);
    CHECK(JS::DecodeScript(cx, options, encoded, &decoded) ==
          JS::TranscodeResult_Failure_WrongCompileOption);
    CHECK(!decoded);
    return true;
}
END_TEST(testXDR_decodeRunOnceMismatchFalseToTrue)

BEGIN_TEST(testXDR_decodeRunOnceMismatchTrueToFalse)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setIsRunOnce(true);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, "42;", 3, options, &script));
    JS::TranscodeBuffer encoded;
    CHECK(JS::EncodeScript(cx, encoded, script) == JS::TranscodeResult_Ok);

    options.setIsRunOnce(false);
    JS::RootedScript decoded(cx);
    CHECK(JS::DecodeScript(cx, options, encoded, &decoded) ==
          JS::TranscodeResult_Failure_WrongCompileOption);
    CHECK(!decoded);
    return true;
}
END_TEST(testXDR_decodeRunOnceMismatchTrueToFalse)

BEGIN_TEST(testXDR_decodeRunOnceMatchingOptions)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    for (unsigned once = 0; once != 2; ++once) {
        JS::CompileOptions options(cx);
        options.setFileAndLine(__FILE__, __LINE__).setIsRunOnce(once != 0);
        JS::RootedScript script(cx);
        CHECK(JS_CompileScript(cx, "42;", 3, options, &script));
        JS::TranscodeBuffer encoded;
        CHECK(JS::EncodeScript(cx, encoded, script) == JS::TranscodeResult_Ok);
        JS::RootedScript decoded(cx);
        CHECK(JS::DecodeScript(cx, options, encoded, &decoded) == JS::TranscodeResult_Ok);
        JS::RootedValue result(cx);
        CHECK(JS_ExecuteScript(cx, decoded, &result));
        if (once) {
            CHECK(!JS_ExecuteScript(cx, decoded, &result));
            CHECK(JS_IsExceptionPending(cx));
            JS_ClearPendingException(cx);
        } else {
            CHECK(JS_ExecuteScript(cx, decoded, &result));
        }
    }
    return true;
}
END_TEST(testXDR_decodeRunOnceMatchingOptions)

BEGIN_TEST(testXDR_source)
{
    const char* samples[] = {
        // This can't possibly fail to compress well, can it?
        "function f(x) { return x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x + x }",
        "short",
        nullptr
    };
    for (const char** s = samples; *s; s++) {
        JS::CompileOptions options(cx);
        options.setFileAndLine(__FILE__, __LINE__);
        JS::RootedScript script(cx);
        CHECK(JS_CompileScript(cx, *s, strlen(*s), options, &script));
        CHECK(script);
        script = FreezeThaw(cx, script);
        CHECK(script);
        JSString* out = JS_DecompileScript(cx, script);
        CHECK(out);
        bool equal;
        CHECK(JS_StringEqualsAscii(cx, out, *s, &equal));
        CHECK(equal);
    }
    return true;
}
END_TEST(testXDR_source)

BEGIN_TEST(testXDR_sourceMap)
{
    const char* sourceMaps[] = {
        "http://example.com/source-map.json",
        "file:///var/source-map.json",
        nullptr
    };
    JS::RootedScript script(cx);
    for (const char** sm = sourceMaps; *sm; sm++) {
        JS::CompileOptions options(cx);
        options.setFileAndLine(__FILE__, __LINE__);
        CHECK(JS_CompileScript(cx, "", 0, options, &script));
        CHECK(script);

        size_t len = strlen(*sm);
        JS::UniqueTwoByteChars expected_wrapper(js::InflateString(cx, *sm, &len));
        char16_t *expected = expected_wrapper.get();
        CHECK(expected);

        // The script source takes responsibility of free'ing |expected|.
        CHECK(script->scriptSource()->setSourceMapURL(cx, expected));
        script = FreezeThaw(cx, script);
        CHECK(script);
        CHECK(script->scriptSource());
        CHECK(script->scriptSource()->hasSourceMapURL());

        const char16_t* actual = script->scriptSource()->sourceMapURL();
        CHECK(actual);

        while (*expected) {
            CHECK(*actual);
            CHECK(*expected == *actual);
            expected++;
            actual++;
        }
        CHECK(!*actual);
    }
    return true;
}
END_TEST(testXDR_sourceMap)

// The callback owns neither the token nor the input buffer. Keep both the
// buffer and this monitor alive until the main thread finishes the task.
struct XDRDecodeCompletion {
    js::Monitor monitor;
    void* token;

    XDRDecodeCompletion() : monitor(js::mutexid::ShellOffThreadState), token(nullptr) {}

    static void callback(void* token, void* data) {
        XDRDecodeCompletion* completion = static_cast<XDRDecodeCompletion*>(data);
        js::AutoLockMonitor lock(completion->monitor);
        completion->token = token;
        lock.notify();
    }
};

BEGIN_TEST(testXDR_manyFunctionsOffThread)
{
    JS::SetBuildIdOp(cx, GetBuildId);

    // Use many distinct compiled function bodies rather than a single large
    // string: this exercises XDR script/function/atom handling at scale.
    js::Vector<char, 0, js::SystemAllocPolicy> source;
    char line[128];
    for (unsigned i = 0; i < 8192; ++i) {
        int len = snprintf(line, sizeof(line),
                           "function f%u(x){var y=x+%u;return (y*3)^%u;}\n",
                           i, i, i);
        CHECK(len > 0 && size_t(len) < sizeof(line));
        CHECK(source.append(line, size_t(len)));
    }
    const char tail[] = "f0(7)+f8191(7);";
    CHECK(source.append(tail, sizeof(tail) - 1));
    CHECK(source.length() > 300000);

    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__)
           .setCanLazilyParse(false)
           .setNoScriptRval(true)
           .setIsRunOnce(true);
    JS::RootedScript original(cx);
    CHECK(JS_CompileScript(cx, source.begin(), source.length(), options, &original));
    CHECK(original);

    JS::TranscodeBuffer encoded;
    CHECK(JS::EncodeScript(cx, encoded, original) == JS::TranscodeResult_Ok);
    CHECK(encoded.length() > 256 * 1024);
    printf("testXDR_manyFunctionsOffThread: source=%lu xdr=%lu\n",
           static_cast<unsigned long>(source.length()),
           static_cast<unsigned long>(encoded.length()));
    fflush(stdout);
    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, encoded.length()));

    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, encoded, 0,
                                    XDRDecodeCompletion::callback, &completion));
    // Match the shell's off-thread compile wait: tasks can be held until an
    // in-progress atoms-zone collection finishes.
    if (js::OffThreadParsingMustWaitForGC(cx->runtime()))
        js::gc::FinishGC(cx);
    void* token;
    {
        js::AutoLockMonitor lock(completion.monitor);
        while (!completion.token)
            lock.wait();
        token = completion.token;
    }

    JS::RootedScript decoded(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(decoded);
    printf("testXDR_manyFunctionsOffThread: callback and finish completed\n");
    fflush(stdout);
    JS::RootedValue result(cx);
    CHECK(JS_ExecuteScript(cx, decoded, &result));
    CHECK(result.isUndefined());
    EVAL("f0(7)+f8191(7)", &result);
    CHECK(result.isInt32() && result.toInt32() == 32770);
    return true;
}
END_TEST(testXDR_manyFunctionsOffThread)

BEGIN_TEST(testPFLazyDefaultFlags)
{
    const char source[] = "function plain(a) { return a; }";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(true);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &script));
    CHECK(script->hasObjects() && script->objects()->length == 1);
    JS::RootedFunction fun(cx, &script->objects()->vector[0]->as<JSFunction>());
    CHECK(fun->isInterpretedLazy());
    CHECK(!fun->lazyScript()->hasRest());
    CHECK(!fun->lazyScript()->hasModuleGoal());
    CHECK(js::LazyScript::NumInnerFunctionsLimit == (1u << 20));
    CHECK(js::LazyScript::NumClosedOverBindingsLimit == (1u << 20));
    return true;
}
END_TEST(testPFLazyDefaultFlags)

BEGIN_TEST(testPFLazyRestSyncAsync)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    const char source[] = "function example(...args) { return args.length; }";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(true);
    JS::RootedScript original(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &original));
    CHECK(original->hasObjects() && original->objects()->length == 1);
    JS::RootedFunction fun(cx, &original->objects()->vector[0]->as<JSFunction>());
    CHECK(fun->isInterpretedLazy() && fun->lazyScript()->hasRest());
    JS::TranscodeBuffer buffer;
    CHECK(JS::EncodeScript(cx, buffer, original) == JS::TranscodeResult_Ok);
    JS::RootedScript sync(cx);
    CHECK(JS::DecodeScript(cx, options, buffer, &sync) == JS::TranscodeResult_Ok);
    CHECK(sync && sync->hasObjects() && sync->objects()->length == 1);
    JS::RootedFunction syncFun(cx, &sync->objects()->vector[0]->as<JSFunction>());
    CHECK(syncFun->isInterpretedLazy());
    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, buffer.length()));
    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, buffer, 0,
                                    XDRDecodeCompletion::callback, &completion));
    if (js::OffThreadParsingMustWaitForGC(cx->runtime()))
        js::gc::FinishGC(cx);
    void* token;
    {
        js::AutoLockMonitor lock(completion.monitor);
        while (!completion.token)
            lock.wait();
        token = completion.token;
    }
    JS::RootedScript async(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(async && async->hasObjects() && async->objects()->length == 1);
    JS::RootedFunction asyncFun(cx, &async->objects()->vector[0]->as<JSFunction>());
    CHECK(asyncFun->isInterpretedLazy());
    CHECK(syncFun->lazyScript()->hasRest());
    CHECK(asyncFun->lazyScript()->hasRest());
    CHECK(!syncFun->lazyScript()->hasModuleGoal());
    CHECK(!asyncFun->lazyScript()->hasModuleGoal());
    return true;
}
END_TEST(testPFLazyRestSyncAsync)

BEGIN_TEST(testPFLazyModuleAndRelazification)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    const char16_t text[] = u"function example(...args) { return args.length; }";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(true);
    JS::SourceBufferHolder src(text, sizeof(text) / sizeof(text[0]) - 1,
                               JS::SourceBufferHolder::NoOwnership);
    JS::RootedObject module(cx);
    CHECK(JS::CompileModule(cx, options, src, &module));
    JS::RootedScript script(cx, JS::GetModuleScript(cx, module));
    CHECK(script && script->hasObjects() && script->objects()->length == 1);
    JS::RootedFunction fun(cx, &script->objects()->vector[0]->as<JSFunction>());
    CHECK(fun->isInterpretedLazy());
    JS::Rooted<js::LazyScript*> lazy(cx, fun->lazyScript());
    CHECK(lazy->hasRest() && lazy->hasModuleGoal());
    js::RootedScope scope(cx, lazy->enclosingScope());
    js::RootedScriptSource source(cx, &script->scriptSourceUnwrap());
    JS::TranscodeBuffer buffer;
    js::XDREncoder encoder(cx, buffer);
    CHECK(js::XDRInterpretedFunction(&encoder, scope, source, &fun));
    js::XDRDecoder decoder(cx, buffer);
    JS::RootedFunction decoded(cx);
    CHECK(js::XDRInterpretedFunction(&decoder, scope, source, &decoded));
    CHECK(decoded->isInterpretedLazy());
    CHECK(decoded->lazyScript()->hasRest() && decoded->lazyScript()->hasModuleGoal());
    CHECK(JSFunction::getOrCreateScript(cx, fun));
    CHECK(fun->nonLazyScript()->isRelazifiable());
    CHECK(fun->nonLazyScript()->maybeLazyScript()->hasModuleGoal());
    JS::TranscodeBuffer eagerBuffer;
    js::XDREncoder eagerEncoder(cx, eagerBuffer);
    CHECK(js::XDRInterpretedFunction(&eagerEncoder, scope, source, &fun));
    js::XDRDecoder eagerDecoder(cx, eagerBuffer);
    JS::RootedFunction eagerDecoded(cx);
    CHECK(js::XDRInterpretedFunction(&eagerDecoder, scope, source, &eagerDecoded));
    CHECK(eagerDecoded->hasScript() && eagerDecoded->nonLazyScript()->maybeLazyScript());
    CHECK(eagerDecoded->nonLazyScript()->maybeLazyScript()->hasRest());
    CHECK(eagerDecoded->nonLazyScript()->maybeLazyScript()->hasModuleGoal());
    return true;
}
END_TEST(testPFLazyModuleAndRelazification)

BEGIN_TEST(testPFRelazificationFlags)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    const char source[] = "function example(...args) { return args.length; }";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(true);
    JS::RootedScript original(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &original));
    CHECK(original->hasObjects() && original->objects()->length == 1);
    JS::RootedFunction fun(cx, &original->objects()->vector[0]->as<JSFunction>());
    CHECK(fun->isInterpretedLazy());
    CHECK(JSFunction::getOrCreateScript(cx, fun));
    CHECK(fun->nonLazyScript()->isRelazifiable());
    CHECK(fun->nonLazyScript()->maybeLazyScript()->hasRest());
    fun->nonLazyScript()->maybeLazyScript()->setHasModuleGoal();
    JS::TranscodeBuffer buffer;
    CHECK(JS::EncodeScript(cx, buffer, original) == JS::TranscodeResult_Ok);
    JS::RootedScript decoded(cx);
    CHECK(JS::DecodeScript(cx, options, buffer, &decoded) == JS::TranscodeResult_Ok);
    CHECK(decoded && decoded->hasObjects() && decoded->objects()->length == 1);
    JS::RootedFunction df(cx, &decoded->objects()->vector[0]->as<JSFunction>());
    CHECK(!df->isInterpretedLazy() && df->nonLazyScript()->maybeLazyScript());
    CHECK(df->nonLazyScript()->maybeLazyScript()->hasRest());
    CHECK(df->nonLazyScript()->maybeLazyScript()->hasModuleGoal());
    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, buffer.length()));
    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, buffer, 0,
                                    XDRDecodeCompletion::callback, &completion));
    if (js::OffThreadParsingMustWaitForGC(cx->runtime()))
        js::gc::FinishGC(cx);
    void* token;
    {
        js::AutoLockMonitor lock(completion.monitor);
        while (!completion.token)
            lock.wait();
        token = completion.token;
    }
    JS::RootedScript async(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(async && async->hasObjects() && async->objects()->length == 1);
    JS::RootedFunction af(cx, &async->objects()->vector[0]->as<JSFunction>());
    CHECK(!af->isInterpretedLazy() && af->nonLazyScript()->maybeLazyScript());
    CHECK(af->nonLazyScript()->maybeLazyScript()->hasRest());
    CHECK(af->nonLazyScript()->maybeLazyScript()->hasModuleGoal());
    return true;
}
END_TEST(testPFRelazificationFlags)

BEGIN_TEST(testPFLazyFlagsRejectInvalidBits)
{
    const char source[] = "function plain(a) { return a; }";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(true);
    JS::RootedScript script(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &script));
    CHECK(script->hasObjects());
    JS::RootedFunction fun(cx, &script->objects()->vector[0]->as<JSFunction>());
    CHECK(fun->isInterpretedLazy());
    JS::Rooted<js::LazyScript*> lazy(cx, fun->lazyScript());
    CHECK(!lazy->hasModuleGoal());
    js::RootedScope scope(cx, lazy->enclosingScope());
    js::RootedScriptSource src(cx, &script->scriptSourceUnwrap());
    JS::TranscodeBuffer a, b;
    js::XDREncoder encoderA(cx, a);
    CHECK(js::XDRInterpretedFunction(&encoderA, scope, src, &fun));
    lazy->setHasModuleGoal();
    js::XDREncoder encoderB(cx, b);
    CHECK(js::XDRInterpretedFunction(&encoderB, scope, src, &fun));
    CHECK(a.length() == b.length());
    size_t differences = 0, changed = 0;
    for (size_t i = 0; i < a.length(); ++i) {
        if (a[i] != b[i]) {
            ++differences;
            changed = i;
        }
    }
    CHECK(differences == 1 && (a[changed] ^ b[changed]) == 2);
    b[changed] |= 0x80;
    js::XDRDecoder decoder(cx, b);
    JS::RootedFunction result(cx);
    CHECK(!js::XDRInterpretedFunction(&decoder, scope, src, &result));
    CHECK(decoder.resultCode() == JS::TranscodeResult_Failure_BadDecode);
    return true;
}
END_TEST(testPFLazyFlagsRejectInvalidBits)

BEGIN_TEST(testPFLegacyHeaderRejected)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    // This is the old schema header with the same testXDR build ID.
    const uint8_t oldHeader[] = { 8, 0, 0, 0, 't', 'e', 's', 't', 'X', 'D', 'R', 0 };
    JS::TranscodeBuffer buffer;
    CHECK(buffer.append(oldHeader, sizeof(oldHeader)));
    JS::RootedScript result(cx);
    CHECK(JS::DecodeScript(cx, buffer, &result) == JS::TranscodeResult_Failure_BadBuildId);
    CHECK(!result);
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__);
    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, buffer.length()));
    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, buffer, 0,
                                    XDRDecodeCompletion::callback, &completion));
    if (js::OffThreadParsingMustWaitForGC(cx->runtime()))
        js::gc::FinishGC(cx);
    void* token;
    {
        js::AutoLockMonitor lock(completion.monitor);
        while (!completion.token)
            lock.wait();
        token = completion.token;
    }
    JS::RootedScript async(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(!async);
    if (JS_IsExceptionPending(cx))
        JS_ClearPendingException(cx);
    return true;
}
END_TEST(testPFLegacyHeaderRejected)

BEGIN_TEST(testPFXDROffThreadRegExp)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    const char source[] = "function sample(s) { return /CNSX-UNIQUE-ABC/i.test(s); } sample('cnsx-unique-abc');";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(false);
    JS::RootedScript original(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &original));
    CHECK(original->hasObjects() && original->objects()->length == 1);
    JS::RootedFunction fun(cx, &original->objects()->vector[0]->as<JSFunction>());
    CHECK(fun->hasScript() && fun->nonLazyScript()->hasObjects());
    CHECK(fun->nonLazyScript()->objects()->length == 1);
    CHECK(fun->nonLazyScript()->objects()->vector[0]->is<js::RegExpObject>());
    JS::TranscodeBuffer buffer;
    CHECK(JS::EncodeScript(cx, buffer, original) == JS::TranscodeResult_Ok);
    JS::RootedScript sync(cx);
    CHECK(JS::DecodeScript(cx, options, buffer, &sync) == JS::TranscodeResult_Ok);
    JS::RootedValue value(cx);
    CHECK(JS_ExecuteScript(cx, sync, &value));
    CHECK(value.isBoolean() && value.toBoolean());
    printf("sync-regexp-decode-pass bytes=%lu\n", (unsigned long)buffer.length()); fflush(stdout);
    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, buffer.length()));
    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, buffer, 0, XDRDecodeCompletion::callback, &completion));
    if (js::OffThreadParsingMustWaitForGC(cx->runtime())) js::gc::FinishGC(cx);
    void* token;
    { js::AutoLockMonitor lock(completion.monitor); while (!completion.token) lock.wait(); token = completion.token; }
    JS::RootedScript async(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(async);
    CHECK(JS_ExecuteScript(cx, async, &value));
    CHECK(value.isBoolean() && value.toBoolean());
    return true;
}
END_TEST(testPFXDROffThreadRegExp)

BEGIN_TEST(testPFXDRRejectInvalidRegExp)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    const char source[] = "function sample(s) { return /CNSX-UNIQUE-ABC/i.test(s); }";
    const char pattern[] = "CNSX-UNIQUE-ABC";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(false);
    JS::RootedScript original(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &original));
    JS::TranscodeBuffer buffer;
    CHECK(JS::EncodeScript(cx, buffer, original) == JS::TranscodeResult_Ok);

    size_t offset = buffer.length();
    for (size_t i = 0; i + sizeof(pattern) - 1 <= buffer.length(); ++i) {
        if (!memcmp(buffer.begin() + i, pattern, sizeof(pattern) - 1))
            offset = i;
    }
    CHECK(offset != buffer.length());
    buffer[offset] = '[';
    for (size_t i = 1; i < sizeof(pattern) - 1; ++i)
        buffer[offset + i] = 'A';

    JS::RootedScript decoded(cx);
    CHECK(JS::DecodeScript(cx, options, buffer, &decoded) != JS::TranscodeResult_Ok);
    CHECK(!decoded);
    if (JS_IsExceptionPending(cx))
        JS_ClearPendingException(cx);

    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, buffer.length()));
    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, buffer, 0,
                                    XDRDecodeCompletion::callback, &completion));
    if (js::OffThreadParsingMustWaitForGC(cx->runtime()))
        js::gc::FinishGC(cx);
    void* token;
    {
        js::AutoLockMonitor lock(completion.monitor);
        while (!completion.token)
            lock.wait();
        token = completion.token;
    }
    JS::RootedScript async(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(!async);
    if (JS_IsExceptionPending(cx))
        JS_ClearPendingException(cx);
    return true;
}
END_TEST(testPFXDRRejectInvalidRegExp)

BEGIN_TEST(testPFXDRRejectUnknownRegExpFlags)
{
    JS::SetBuildIdOp(cx, GetBuildId);
    const char source[] = "function sample(s) { return /CNSX-UNIQUE-ABC/i.test(s); }";
    const char pattern[] = "CNSX-UNIQUE-ABC";
    JS::CompileOptions options(cx);
    options.setFileAndLine(__FILE__, __LINE__).setCanLazilyParse(false);
    JS::RootedScript original(cx);
    CHECK(JS_CompileScript(cx, source, strlen(source), options, &original));
    JS::TranscodeBuffer buffer;
    CHECK(JS::EncodeScript(cx, buffer, original) == JS::TranscodeResult_Ok);
    size_t offset = buffer.length();
    for (size_t i = 0; i + sizeof(pattern) - 1 <= buffer.length(); ++i) {
        if (!memcmp(buffer.begin() + i, pattern, sizeof(pattern) - 1))
            offset = i;
    }
    CHECK(offset != buffer.length());
    size_t flags = offset + sizeof(pattern) - 1;
    CHECK(flags + 4 <= buffer.length());
    CHECK(buffer[flags] == 1 && !buffer[flags + 1] &&
          !buffer[flags + 2] && !buffer[flags + 3]);
    buffer[flags + 1] = 1;
    JS::RootedScript decoded(cx);
    CHECK(JS::DecodeScript(cx, options, buffer, &decoded) ==
          JS::TranscodeResult_Failure_BadDecode);
    CHECK(!decoded);
    options.forceAsync = true;
    CHECK(JS::CanCompileOffThread(cx, options, buffer.length()));
    XDRDecodeCompletion completion;
    CHECK(JS::DecodeOffThreadScript(cx, options, buffer, 0,
                                    XDRDecodeCompletion::callback, &completion));
    if (js::OffThreadParsingMustWaitForGC(cx->runtime()))
        js::gc::FinishGC(cx);
    void* token;
    {
        js::AutoLockMonitor lock(completion.monitor);
        while (!completion.token)
            lock.wait();
        token = completion.token;
    }
    JS::RootedScript async(cx, JS::FinishOffThreadScriptDecoder(cx, token));
    CHECK(!async);
    if (JS_IsExceptionPending(cx))
        JS_ClearPendingException(cx);
    return true;
}
END_TEST(testPFXDRRejectUnknownRegExpFlags)
