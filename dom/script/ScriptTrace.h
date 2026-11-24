/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_ScriptTrace_h
#define mozilla_dom_ScriptTrace_h

#include "ScriptLoader.h"

namespace mozilla {
namespace dom {
namespace script {

#define TRACE_FOR_TEST(elem, str)                                  \
  PR_BEGIN_MACRO                                                   \
  nsresult rv = NS_OK;                                             \
  rv = script::TestingDispatchEvent(elem, NS_LITERAL_STRING(str)); \
  NS_ENSURE_SUCCESS(rv, rv);                                       \
  PR_END_MACRO

#define TRACE_FOR_TEST_NONE(elem, str)                        \
  PR_BEGIN_MACRO                                              \
  script::TestingDispatchEvent(elem, NS_LITERAL_STRING(str)); \
  PR_END_MACRO

nsresult TestingDispatchEvent(nsIScriptElement* aScriptElement,
                              const nsAString& aEventType);

} // namespace script
} // namespace dom
} // namespace mozilla

#endif
