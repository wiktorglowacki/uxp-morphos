/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "builtin/TestingFunctions.h"
#include "js/StructuredClone.h"
#include "mozilla/EndianUtils.h"

#include "jsapi-tests/tests.h"

using namespace js;

BEGIN_TEST(testStructuredClone_object)
{
    JS::RootedObject g1(cx, createGlobal());
    JS::RootedObject g2(cx, createGlobal());
    CHECK(g1);
    CHECK(g2);

    JS::RootedValue v1(cx);

    {
        JSAutoCompartment ac(cx, g1);
        JS::RootedValue prop(cx, JS::Int32Value(1337));

        JS::RootedObject obj(cx, JS_NewPlainObject(cx));
        v1 = JS::ObjectOrNullValue(obj);
        CHECK(v1.isObject());
        CHECK(JS_SetProperty(cx, obj, "prop", prop));
    }

    {
        JSAutoCompartment ac(cx, g2);
        JS::RootedValue v2(cx);

        CHECK(JS_StructuredClone(cx, v1, &v2, nullptr, nullptr));
        CHECK(v2.isObject());
        JS::RootedObject obj(cx, &v2.toObject());

        JS::RootedValue prop(cx);
        CHECK(JS_GetProperty(cx, obj, "prop", &prop));
        CHECK(prop.isInt32());
        CHECK(&v1.toObject() != obj);
        CHECK_EQUAL(prop.toInt32(), 1337);
    }

    return true;
}
END_TEST(testStructuredClone_object)

BEGIN_TEST(testStructuredClone_string)
{
    JS::RootedObject g1(cx, createGlobal());
    JS::RootedObject g2(cx, createGlobal());
    CHECK(g1);
    CHECK(g2);

    JS::RootedValue v1(cx);

    {
        JSAutoCompartment ac(cx, g1);
        JS::RootedValue prop(cx, JS::Int32Value(1337));

        v1 = JS::StringValue(JS_NewStringCopyZ(cx, "Hello World!"));
        CHECK(v1.isString());
        CHECK(v1.toString());
    }

    {
        JSAutoCompartment ac(cx, g2);
        JS::RootedValue v2(cx);

        CHECK(JS_StructuredClone(cx, v1, &v2, nullptr, nullptr));
        CHECK(v2.isString());
        CHECK(v2.toString());

        JS::RootedValue expected(cx, JS::StringValue(
            JS_NewStringCopyZ(cx, "Hello World!")));
        CHECK_SAME(v2, expected);
    }

    return true;
}
END_TEST(testStructuredClone_string)

namespace {

struct TransferCleanupState {
    static const uint32_t Tag = JS_SCTAG_USER_MIN + 1;
    uint8_t markers[3] = {};
    unsigned written = 0;
    unsigned read = 0;
    unsigned freed[3] = {};
    bool valid = true;
    bool failSecondRead = false;

    static bool writeTransfer(JSContext*, JS::HandleObject, void* closure,
                              uint32_t* tag, JS::TransferableOwnership* ownership,
                              void** content, uint64_t* extraData) {
        auto state = static_cast<TransferCleanupState*>(closure);
        if (state->written >= 3)
            return false;
        unsigned index = state->written++;
        *tag = Tag;
        *ownership = JS::SCTAG_TMO_CUSTOM;
        *content = &state->markers[index];
        *extraData = index;
        return true;
    }

    static bool readTransfer(JSContext* cx, JSStructuredCloneReader*, uint32_t tag,
                             void* content, uint64_t extraData, void* closure,
                             JS::MutableHandleObject result) {
        auto state = static_cast<TransferCleanupState*>(closure);
        state->valid &= tag == Tag && extraData < 3 &&
                        content == &state->markers[extraData];
        ++state->read;
        if (state->failSecondRead && state->read == 2) {
            JS_ReportErrorASCII(cx, "intentional transfer read failure");
            return false;
        }
        result.set(JS_NewPlainObject(cx));
        return result.get() != nullptr;
    }

    static void freeTransfer(uint32_t tag, JS::TransferableOwnership ownership,
                              void* content, uint64_t extraData, void* closure) {
        auto state = static_cast<TransferCleanupState*>(closure);
        // Compare identities only: a bad decoded pointer must never be freed or
        // dereferenced by this regression.
        state->valid &= tag == Tag && ownership == JS::SCTAG_TMO_CUSTOM &&
                        extraData < 3 && content == &state->markers[extraData];
        if (extraData < 3)
            ++state->freed[extraData];
    }
};

const uint32_t TransferCleanupState::Tag;

const JSStructuredCloneCallbacks TransferCleanupCallbacks = {
    nullptr, nullptr, nullptr,
    TransferCleanupState::readTransfer,
    TransferCleanupState::writeTransfer,
    TransferCleanupState::freeTransfer
};

} // namespace

BEGIN_TEST(testStructuredClone_transferCleanup)
{
    // Unread, partially read, and completely read transfer maps must all retain
    // the little-endian representation used by the serializer.
    for (unsigned mode = 0; mode < 3; ++mode) {
        TransferCleanupState state;
        state.failSecondRead = mode == 1;
        JSAutoStructuredCloneBuffer buffer(JS::StructuredCloneScope::SameProcessSameThread,
                                           &TransferCleanupCallbacks, &state);
        JS::RootedObject transfers(cx, JS_NewArrayObject(cx, 3));
        CHECK(transfers);
        for (unsigned i = 0; i < 3; ++i) {
            JS::RootedObject obj(cx, JS_NewPlainObject(cx));
            CHECK(obj);
            JS::RootedValue value(cx, JS::ObjectValue(*obj));
            CHECK(JS_SetElement(cx, transfers, i, value));
        }
        JS::RootedValue value(cx, JS::ObjectValue(*transfers));
        CHECK(buffer.write(cx, value, value, JS::CloneDataPolicy(),
                           &TransferCleanupCallbacks, &state));
        CHECK_EQUAL(state.written, 3u);

        if (mode != 0) {
            JS::RootedValue result(cx);
            bool ok = buffer.read(cx, &result, &TransferCleanupCallbacks, &state);
            CHECK_EQUAL(ok, mode == 2);
            if (!ok) {
                CHECK(JS_IsExceptionPending(cx));
                JS_ClearPendingException(cx);
            }
            CHECK_EQUAL(state.read, mode == 1 ? 2u : 3u);
        }

        // Clone header, transfer header, count, then three tag/pointer/index
        // entries. Inspect bytes, not native words, even on a big-endian host.
        uint8_t bytes[12 * sizeof(uint64_t)];
        auto iter = buffer.data().Start();
        CHECK(buffer.data().ReadBytes(iter, reinterpret_cast<char*>(bytes), sizeof(bytes)));
        uint64_t header = mozilla::LittleEndian::readUint64(bytes + 8);
        CHECK_EQUAL(uint32_t(header >> 32), 0xFFFF0200u); // Transfer-map header.
        CHECK_EQUAL(uint32_t(header), mode); // UNREAD, TRANSFERRING, TRANSFERRED.
        for (unsigned i = 0; i < 3; ++i) {
            uint64_t entry = mozilla::LittleEndian::readUint64(bytes + (3 + 3 * i) * 8);
            CHECK_EQUAL(uint32_t(entry >> 32), TransferCleanupState::Tag);
            bool consumed = mode == 2 || (mode == 1 && i == 0);
            CHECK_EQUAL(uint32_t(entry), uint32_t(consumed ? JS::SCTAG_TMO_UNOWNED
                                                         : JS::SCTAG_TMO_CUSTOM));
        }

        buffer.clear();
        CHECK(state.valid);
        for (unsigned i = 0; i < 3; ++i) {
            unsigned expected = mode == 0 || (mode == 1 && i != 0) ? 1 : 0;
            CHECK_EQUAL(state.freed[i], expected);
        }
        buffer.clear();
        for (unsigned i = 0; i < 3; ++i) {
            unsigned expected = mode == 0 || (mode == 1 && i != 0) ? 1 : 0;
            CHECK_EQUAL(state.freed[i], expected);
        }
    }
    return true;
}
END_TEST(testStructuredClone_transferCleanup)

struct StructuredCloneTestPrincipals final : public JSPrincipals {
    uint32_t rank;

    explicit StructuredCloneTestPrincipals(uint32_t rank, int32_t rc = 1) : rank(rank) {
        this->refcount = rc;
    }

    bool write(JSContext* cx, JSStructuredCloneWriter* writer) override {
        return JS_WriteUint32Pair(writer, rank, 0);
    }

    static bool read(JSContext* cx, JSStructuredCloneReader *reader, JSPrincipals** outPrincipals) {
        uint32_t rank;
        uint32_t unused;
        if (!JS_ReadUint32Pair(reader, &rank, &unused))
            return false;

        *outPrincipals = new StructuredCloneTestPrincipals(rank);
        return !!*outPrincipals;
    }

    static void destroy(JSPrincipals* p) {
        auto p1 = static_cast<StructuredCloneTestPrincipals*>(p);
        delete p1;
    }

    static uint32_t getRank(JSPrincipals* p) {
        if (!p)
            return 0;
        return static_cast<StructuredCloneTestPrincipals*>(p)->rank;
    }

    static bool subsumes(JSPrincipals* a, JSPrincipals* b) {
        return getRank(a) > getRank(b);
    }

    static JSSecurityCallbacks securityCallbacks;

    static StructuredCloneTestPrincipals testPrincipals;
};

JSSecurityCallbacks StructuredCloneTestPrincipals::securityCallbacks = {
    nullptr, // contentSecurityPolicyAllows
    subsumes
};

BEGIN_TEST(testStructuredClone_SavedFrame)
{
    JS_SetSecurityCallbacks(cx, &StructuredCloneTestPrincipals::securityCallbacks);
    JS_InitDestroyPrincipalsCallback(cx, StructuredCloneTestPrincipals::destroy);
    JS_InitReadPrincipalsCallback(cx, StructuredCloneTestPrincipals::read);

    auto testPrincipals = new StructuredCloneTestPrincipals(42, 0);
    CHECK(testPrincipals);

    auto DONE = (JSPrincipals*) 0xDEADBEEF;

    struct {
        const char* name;
        JSPrincipals* principals;
    } principalsToTest[] = {
        { "IsSystem", &js::ReconstructedSavedFramePrincipals::IsSystem },
        { "IsNotSystem", &js::ReconstructedSavedFramePrincipals::IsNotSystem },
        { "testPrincipals", testPrincipals },
        { "nullptr principals", nullptr },
        { "DONE", DONE }
    };

    const char* FILENAME = "filename.js";

    for (auto* pp = principalsToTest; pp->principals != DONE; pp++) {
        fprintf(stderr, "Testing with principals '%s'\n", pp->name);

	JS::CompartmentOptions options;
        JS::RootedObject g(cx, JS_NewGlobalObject(cx, getGlobalClass(), pp->principals,
                                                  JS::FireOnNewGlobalHook, options));
        CHECK(g);
        JSAutoCompartment ac(cx, g);

        CHECK(js::DefineTestingFunctions(cx, g, false, false));

        JS::RootedValue srcVal(cx);
        CHECK(evaluate("(function one() {                      \n"  // 1
                       "  return (function two() {             \n"  // 2
                       "    return (function three() {         \n"  // 3
                       "      return saveStack();              \n"  // 4
                       "    }());                              \n"  // 5
                       "  }());                                \n"  // 6
                       "}());                                  \n", // 7
                       FILENAME,
                       1,
                       &srcVal));

        CHECK(srcVal.isObject());
        JS::RootedObject srcObj(cx, &srcVal.toObject());

        CHECK(srcObj->is<js::SavedFrame>());
        js::RootedSavedFrame srcFrame(cx, &srcObj->as<js::SavedFrame>());

        CHECK(srcFrame->getPrincipals() == pp->principals);

        JS::RootedValue destVal(cx);
        CHECK(JS_StructuredClone(cx, srcVal, &destVal, nullptr, nullptr));

        CHECK(destVal.isObject());
        JS::RootedObject destObj(cx, &destVal.toObject());

        CHECK(destObj->is<js::SavedFrame>());
        auto destFrame = &destObj->as<js::SavedFrame>();

        size_t framesCopied = 0;
        for (auto& f : *destFrame) {
            framesCopied++;

            CHECK(&f != srcFrame);

            if (pp->principals == testPrincipals) {
                // We shouldn't get a pointer to the same
                // StructuredCloneTestPrincipals instance since we should have
                // serialized and then deserialized it into a new instance.
                CHECK(f.getPrincipals() != pp->principals);

                // But it should certainly have the same rank.
                CHECK(StructuredCloneTestPrincipals::getRank(f.getPrincipals()) ==
                      StructuredCloneTestPrincipals::getRank(pp->principals));
            } else {
                // For our singleton principals, we should always get the same
                // pointer back.
                CHECK(js::ReconstructedSavedFramePrincipals::is(pp->principals) ||
                      pp->principals == nullptr);
                CHECK(f.getPrincipals() == pp->principals);
            }

            CHECK(EqualStrings(f.getSource(), srcFrame->getSource()));
            CHECK(f.getLine() == srcFrame->getLine());
            CHECK(f.getColumn() == srcFrame->getColumn());
            CHECK(EqualStrings(f.getFunctionDisplayName(), srcFrame->getFunctionDisplayName()));

            srcFrame = srcFrame->getParent();
        }

        // Four function frames + one global frame.
        CHECK(framesCopied == 4);
    }

    return true;
}
END_TEST(testStructuredClone_SavedFrame)
