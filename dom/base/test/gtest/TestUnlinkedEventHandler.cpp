/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "nsString.h"
#include "mozilla/DOMEventTargetHelper.h"
#include "mozilla/dom/EventHandlerBinding.h"
#include "mozilla/dom/ScriptSettings.h"
#include "mozilla/dom/SimpleGlobalObject.h"
#include "nsGkAtoms.h"

using namespace mozilla;
using namespace mozilla::dom;

namespace {

class TestEventTarget final : public DOMEventTargetHelper
{
  JSObject* WrapObject(JSContext*, JS::Handle<JSObject*>) override
  {
    return nullptr;
  }
};

bool Handler(JSContext* aCx, unsigned aArgc, JS::Value* aVp)
{
  JS::CallArgsFromVp(aArgc, aVp).rval().setUndefined();
  return true;
}

TEST(DOMEventTargetHelper, UnlinkedCallbackGetter)
{
  AutoJSAPI jsapi;
  jsapi.Init();
  JSContext* cx = jsapi.cx();
  JS::Rooted<JSObject*> global(cx,
    SimpleGlobalObject::Create(SimpleGlobalObject::GlobalType::BindingDetail));
  ASSERT_TRUE(global);
  JSAutoCompartment ac(cx, global);
  JS::Rooted<JSFunction*> function(cx, JS_NewFunction(cx, Handler, 0, 0, "handler"));
  ASSERT_TRUE(function);
  JS::Rooted<JSObject*> callable(cx, JS_GetFunctionObject(function));
  RefPtr<EventHandlerNonNull> handler = new EventHandlerNonNull(cx, callable, nullptr);
  RefPtr<TestEventTarget> target = new TestEventTarget();
  JS::Rooted<JS::Value> value(cx);
  target->GetEventHandler(nsGkAtoms::onload, cx, value.address());
  EXPECT_TRUE(value.isNull());

  target->SetEventHandler(nsGkAtoms::onload, EmptyString(), handler);
  target->GetEventHandler(nsGkAtoms::onload, cx, value.address());
  ASSERT_TRUE(value.isObject());
  EXPECT_EQ(callable.get(), &value.toObject());

  nsXPCOMCycleCollectionParticipant* participant = nullptr;
  ASSERT_EQ(NS_OK, handler->QueryInterface(NS_GET_IID(nsXPCOMCycleCollectionParticipant),
                                         reinterpret_cast<void**>(&participant)));
  nsISupports* supports = nullptr;
  ASSERT_EQ(NS_OK, handler->QueryInterface(NS_GET_IID(nsCycleCollectionISupports),
                                         reinterpret_cast<void**>(&supports)));
  participant->Unlink(supports);
  target->GetEventHandler(nsGkAtoms::onload, cx, value.address());
  EXPECT_TRUE(value.isNull());
}

} // namespace
