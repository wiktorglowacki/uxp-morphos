/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 4 -*-
 *
 * Tests that the column number of error reports is properly copied over from
 * other reports when invoked from the C++ api.
 */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "jsapi-tests/tests.h"
#include "jsexn.h"

BEGIN_TEST(testErrorCopying_columnCopied)
{
        //0        1         2
        //1234567890123456789012345678
    EXEC("function check() { Object; foo; }");

    JS::RootedValue rval(cx);
    CHECK(!JS_CallFunctionName(cx, global, "check", JS::HandleValueArray::empty(),
                               &rval));
    JS::RootedValue exn(cx);
    CHECK(JS_GetPendingException(cx, &exn));
    JS_ClearPendingException(cx);

    js::ErrorReport report(cx);
    CHECK(report.init(cx, exn, js::ErrorReport::WithSideEffects));

    CHECK_EQUAL(report.report()->column, 28u);
    return true;
}

END_TEST(testErrorCopying_columnCopied)

static const JSErrorFormatString*
CustomErrorMessage(void*, const unsigned errorNumber)
{
    static const JSErrorFormatString custom = {
        "CUSTOM_BAD_RADIX", "custom error", 0, JSEXN_TYPEERR
    };
    return errorNumber == JSMSG_BAD_RADIX ? &custom : nullptr;
}

BEGIN_TEST(testErrorCopying_callbackName)
{
    JS_ReportErrorNumberASCII(cx, CustomErrorMessage, nullptr, JSMSG_BAD_RADIX);
    JS::RootedValue exn(cx);
    CHECK(JS_GetPendingException(cx, &exn));
    JS_ClearPendingException(cx);
    js::ErrorReport report(cx);
    CHECK(report.init(cx, exn, js::ErrorReport::WithSideEffects));
    CHECK_EQUAL(report.report()->errorNumber, unsigned(JSMSG_BAD_RADIX));
    CHECK(report.report()->errorMessageName);
    CHECK(strcmp(report.report()->errorMessageName, "CUSTOM_BAD_RADIX") == 0);

    js::UniquePtr<JSErrorReport> copy(js::CopyErrorReport(cx, report.report()));
    CHECK(copy);
    CHECK(copy->errorMessageName == report.report()->errorMessageName);

    JSErrorNotes::Note note;
    note.errorMessageName = report.report()->errorMessageName;
    js::UniquePtr<JSErrorNotes::Note> noteCopy(js::CopyErrorNote(cx, &note));
    CHECK(noteCopy);
    CHECK(noteCopy->errorMessageName == note.errorMessageName);

    JSErrorReport unnamed;
    copy.reset(js::CopyErrorReport(cx, &unnamed));
    CHECK(copy);
    CHECK(!copy->errorMessageName);
    note.errorMessageName = nullptr;
    noteCopy.reset(js::CopyErrorNote(cx, &note));
    CHECK(noteCopy);
    CHECK(!noteCopy->errorMessageName);

    JS_ReportErrorASCII(cx, "direct error");
    CHECK(JS_GetPendingException(cx, &exn));
    JS_ClearPendingException(cx);
    js::ErrorReport direct(cx);
    CHECK(direct.init(cx, exn, js::ErrorReport::WithSideEffects));
    CHECK(direct.report()->errorMessageName);
    CHECK(strcmp(direct.report()->errorMessageName, "JSMSG_USER_DEFINED_ERROR") == 0);
    return true;
}
END_TEST(testErrorCopying_callbackName)
