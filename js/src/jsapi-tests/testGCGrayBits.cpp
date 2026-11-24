/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "mozilla/ScopeExit.h"

#include "gc/Zone.h"
#include "js/SliceBudget.h"
#include "js/TracingAPI.h"
#include "vm/BigIntType.h"
#include "jsapi-tests/tests.h"

BEGIN_TEST(testGCGrayBitsCCVisibleZones)
{
    JS_SetGCParameter(cx, JSGC_MODE, JSGC_MODE_INCREMENTAL);
    JS_GC(cx);
    CHECK(cx->areGCGrayBitsValid());

    JS::CompartmentOptions options;
    JS::RootedObject other(cx, JS_NewGlobalObject(cx, getGlobalClass(), nullptr,
                                                 JS::FireOnNewGlobalHook, options));
    CHECK(other);
    CHECK(other->zone() != global->zone());

    cx->setGCGrayBitsValid(false);
    JS::PrepareZoneForGC(global->zone());
    JS::GCForReason(cx, GC_NORMAL, JS::gcreason::API);
    CHECK(!cx->areGCGrayBitsValid());

    // The atoms zone cannot contain gray objects and need not be collected.
    for (js::ZonesIter zone(cx, js::SkipAtoms); !zone.done(); zone.next())
        JS::PrepareZoneForGC(zone);
    JS::GCForReason(cx, GC_NORMAL, JS::gcreason::API);
    CHECK(!cx->gc.isFullGc());
    CHECK(cx->areGCGrayBitsValid());
    CHECK(JS_IsGlobalObject(other));
    return true;
}
END_TEST(testGCGrayBitsCCVisibleZones)

BEGIN_TEST(testGCReadAndPreWriteBarriers)
{
    JS_SetGCParameter(cx, JSGC_MODE, JSGC_MODE_INCREMENTAL);
    JS::Heap<JSObject*> grayRoot;
    JS_SetGrayGCRootsTracer(cx, [](JSTracer* trc, void* data) {
        JS::TraceEdge(trc, static_cast<JS::Heap<JSObject*>*>(data), "test gray root");
    }, &grayRoot);
    auto clearTracer = mozilla::MakeScopeExit([&] {
        JS_SetGrayGCRootsTracer(cx, nullptr, nullptr);
    });
    JS::RootedObject object(cx, JS_NewPlainObject(cx));
    CHECK(object);
    CHECK(js::gc::IsInsideNursery(object));
    JS::IncrementalPreWriteBarrier(object);
    JS::IncrementalReadBarrier(JS::GCCellPtr(object.get()));
    grayRoot = object;
    object = nullptr;
    JS_GC(cx);
    JSObject* raw = grayRoot.unbarrieredGet();
    CHECK(JS::ObjectIsMarkedGray(raw));

    JS::IncrementalPreWriteBarrier(raw);
    JS::IncrementalObjectBarrier(raw);
    JS::IncrementalReferenceBarrier(JS::GCCellPtr(raw));
    JS::IncrementalValueBarrier(JS::ObjectValue(*raw));
    CHECK(JS::ObjectIsMarkedGray(raw));
    JS::ObjectPtr holder(raw);
    holder.writeBarrierPre(cx);
    CHECK(JS::ObjectIsMarkedGray(raw));
    holder = nullptr;
    CHECK(JS::ObjectIsMarkedGray(raw));
    holder.init(raw);
    holder.finalize(cx);
    CHECK(JS::ObjectIsMarkedGray(raw));
    JS::IncrementalReadBarrier(JS::GCCellPtr(raw));
    CHECK(!JS::ObjectIsMarkedGray(raw));

    JS_GC(cx);
    raw = grayRoot.unbarrieredGet();
    CHECK(JS::ObjectIsMarkedGray(raw));
    JS::ExposeObjectToActiveJS(raw);
    CHECK(!JS::ObjectIsMarkedGray(raw));
    JS::IncrementalPreWriteBarrier(nullptr);
    JS::IncrementalReadBarrier(nullptr);
    JS::IncrementalReferenceBarrier(nullptr);
    JS::IncrementalValueBarrier(JS::UndefinedValue());

    JS::RootedString string(cx, JS_NewStringCopyZ(cx, "GC read barrier string"));
    CHECK(string);
    JS::StringReadBarrier(string);
    JS::MarkStringAsLive(JS::GetStringZone(string), string);
    JS::RootedBigInt bigint(cx, JS::BigInt::createFromInt64(cx, 123));
    CHECK(bigint);
    JS::IncrementalReadBarrier(JS::GCCellPtr(bigint.get()));
    JS::IncrementalValueBarrier(JS::BigIntValue(bigint));

    JS::PrepareForFullGC(cx);
    js::SliceBudget budget(js::WorkBudget(1));
    cx->gc.startDebugGC(GC_NORMAL, budget);
    CHECK(JS::IsIncrementalGCInProgress(cx));
    CHECK(JS::IsIncrementalBarrierNeeded(cx));
    JS::IncrementalReadBarrier(JS::GCCellPtr(grayRoot.unbarrieredGet()));
    JS::IncrementalReadBarrier(JS::GCCellPtr(string.get()));
    JS::IncrementalReadBarrier(JS::GCCellPtr(bigint.get()));
    JS::FinishIncrementalGC(cx, JS::gcreason::API);
    CHECK(!JS::ObjectIsMarkedGray(grayRoot.unbarrieredGet()));
    return true;
}
END_TEST(testGCReadAndPreWriteBarriers)
