/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "nsString.h"
#include "mozilla/dom/ScriptSettings.h"
#include "mozilla/dom/SimpleGlobalObject.h"
#include "jsfriendapi.h"

using namespace mozilla::dom;

TEST(SimpleGlobalObject, SeparateCompartmentsShareSystemZone)
{
  AutoJSAPI jsapi;
  jsapi.Init();
  JSContext* cx = jsapi.cx();
  JS::Rooted<JSObject*> first(cx,
    SimpleGlobalObject::Create(SimpleGlobalObject::GlobalType::BindingDetail));
  ASSERT_TRUE(first);
  JS::Rooted<JSObject*> second(cx,
    SimpleGlobalObject::Create(SimpleGlobalObject::GlobalType::BindingDetail));
  ASSERT_TRUE(second);

  EXPECT_TRUE(js::IsSystemZone(JS::GetObjectZone(first)));
  EXPECT_EQ(JS::GetObjectZone(first), JS::GetObjectZone(second));
  EXPECT_NE(js::GetObjectCompartment(first), js::GetObjectCompartment(second));
  EXPECT_TRUE(JS::CompartmentCreationOptionsRef(js::GetObjectCompartment(first))
                .invisibleToDebugger());
  EXPECT_FALSE(js::IsSystemCompartment(js::GetObjectCompartment(first)));
}
