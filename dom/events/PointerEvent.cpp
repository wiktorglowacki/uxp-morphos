/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 *
 * Portions Copyright 2013 Microsoft Open Technologies, Inc. */

#include "mozilla/dom/PointerEvent.h"
#include "mozilla/MouseEvents.h"
#include "prtime.h"

namespace mozilla {
namespace dom {

PointerEvent::PointerEvent(EventTarget* aOwner,
                           nsPresContext* aPresContext,
                           WidgetMouseEvent* aEvent)
  : MouseEvent(aOwner, aPresContext,
               aEvent ? aEvent :
                        new WidgetPointerEvent(false, eVoidEvent, nullptr))
{
  NS_ASSERTION(mEvent->mClass == ePointerEventClass ||
               mEvent->mClass == eMouseEventClass,
               "event type mismatch ePointerEventClass");

  WidgetMouseEvent* mouseEvent = mEvent->AsMouseEvent();
  if (aEvent) {
    mEventIsInternal = false;
  } else {
    mEventIsInternal = true;
    mEvent->mTime = PR_Now();
    mEvent->mRefPoint = LayoutDeviceIntPoint(0, 0);
    mouseEvent->inputSource = nsIDOMMouseEvent::MOZ_SOURCE_UNKNOWN;
  }
  // 5.2 Pointer Event types, for all pointer events, |detail| attribute SHOULD
  // be 0.  A click keeps its click count (UI Events).
  if (mEvent->mClass == ePointerEventClass) {
    mDetail = 0;
  }
}

static uint16_t
ConvertStringToPointerType(const nsAString& aPointerTypeArg)
{
  if (aPointerTypeArg.EqualsLiteral("mouse")) {
    return nsIDOMMouseEvent::MOZ_SOURCE_MOUSE;
  }
  if (aPointerTypeArg.EqualsLiteral("pen")) {
    return nsIDOMMouseEvent::MOZ_SOURCE_PEN;
  }
  if (aPointerTypeArg.EqualsLiteral("touch")) {
    return nsIDOMMouseEvent::MOZ_SOURCE_TOUCH;
  }

  return nsIDOMMouseEvent::MOZ_SOURCE_UNKNOWN;
}

void
ConvertPointerTypeToString(uint16_t aPointerTypeSrc, nsAString& aPointerTypeDest)
{
  switch (aPointerTypeSrc) {
    case nsIDOMMouseEvent::MOZ_SOURCE_MOUSE:
      aPointerTypeDest.AssignLiteral("mouse");
      break;
    case nsIDOMMouseEvent::MOZ_SOURCE_PEN:
      aPointerTypeDest.AssignLiteral("pen");
      break;
    case nsIDOMMouseEvent::MOZ_SOURCE_TOUCH:
      aPointerTypeDest.AssignLiteral("touch");
      break;
    default:
      aPointerTypeDest.Truncate();
      break;
  }
}

// static
already_AddRefed<PointerEvent>
PointerEvent::Constructor(EventTarget* aOwner,
                          const nsAString& aType,
                          const PointerEventInit& aParam)
{
  RefPtr<PointerEvent> e = new PointerEvent(aOwner, nullptr, nullptr);
  bool trusted = e->Init(aOwner);

  e->InitMouseEvent(aType, aParam.mBubbles, aParam.mCancelable,
                    aParam.mView, aParam.mDetail, aParam.mScreenX,
                    aParam.mScreenY, aParam.mClientX, aParam.mClientY,
                    false, false, false, false, aParam.mButton,
                    aParam.mRelatedTarget);
  e->InitializeExtraMouseEventDictionaryMembers(aParam);

  WidgetPointerEvent* widgetEvent = e->mEvent->AsPointerEvent();
  widgetEvent->pointerId = aParam.mPointerId;
  widgetEvent->mWidth = aParam.mWidth;
  widgetEvent->mHeight = aParam.mHeight;
  widgetEvent->pressure = aParam.mPressure;
  widgetEvent->tangentialPressure = aParam.mTangentialPressure;
  widgetEvent->tiltX = aParam.mTiltX;
  widgetEvent->tiltY = aParam.mTiltY;
  widgetEvent->twist = aParam.mTwist;
  widgetEvent->inputSource = ConvertStringToPointerType(aParam.mPointerType);
  widgetEvent->mIsPrimary = aParam.mIsPrimary;
  widgetEvent->buttons = aParam.mButtons;

  e->SetTrusted(trusted);
  e->SetComposed(aParam.mComposed);
  return e.forget();
}

// static
already_AddRefed<PointerEvent>
PointerEvent::Constructor(const GlobalObject& aGlobal,
                          const nsAString& aType,
                          const PointerEventInit& aParam,
                          ErrorResult& aRv)
{
  nsCOMPtr<EventTarget> owner = do_QueryInterface(aGlobal.GetAsSupports());
  return Constructor(owner, aType, aParam);
}

// A click or contextmenu that no pointing device produced: element.click(),
// keyboard activation, the context menu key.  Pointer Events gives these
// pointerId -1, isPrimary false and pointerType "".
static bool
IsNotFromPointer(WidgetEvent* aEvent)
{
  WidgetMouseEvent* mouseEvent = aEvent->AsMouseEvent();
  return !aEvent->AsPointerEvent() &&
         (mouseEvent->inputSource == nsIDOMMouseEvent::MOZ_SOURCE_UNKNOWN ||
          mouseEvent->inputSource == nsIDOMMouseEvent::MOZ_SOURCE_KEYBOARD ||
          mouseEvent->IsContextMenuKeyEvent());
}

void
PointerEvent::GetPointerType(nsAString& aPointerType)
{
  if (IsNotFromPointer(mEvent)) {
    aPointerType.Truncate();
    return;
  }
  ConvertPointerTypeToString(mEvent->AsMouseEvent()->inputSource, aPointerType);
}

int32_t
PointerEvent::PointerId()
{
  return IsNotFromPointer(mEvent) ? -1 : mEvent->AsMouseEvent()->pointerId;
}

int32_t
PointerEvent::Width()
{
  WidgetPointerEvent* pointerEvent = mEvent->AsPointerEvent();
  return pointerEvent ? pointerEvent->mWidth : 1;
}

int32_t
PointerEvent::Height()
{
  WidgetPointerEvent* pointerEvent = mEvent->AsPointerEvent();
  return pointerEvent ? pointerEvent->mHeight : 1;
}

float
PointerEvent::Pressure()
{
  return mEvent->AsMouseEvent()->pressure;
}

float
PointerEvent::TangentialPressure()
{
  return mEvent->AsMouseEvent()->tangentialPressure;
}

int32_t
PointerEvent::TiltX()
{
  return mEvent->AsMouseEvent()->tiltX;
}

int32_t
PointerEvent::TiltY()
{
  return mEvent->AsMouseEvent()->tiltY;
}

int32_t
PointerEvent::Twist()
{
  return mEvent->AsMouseEvent()->twist;
}

bool
PointerEvent::IsPrimary()
{
  WidgetPointerEvent* pointerEvent = mEvent->AsPointerEvent();
  return pointerEvent ? pointerEvent->mIsPrimary : !IsNotFromPointer(mEvent);
}

} // namespace dom
} // namespace mozilla

using namespace mozilla;
using namespace mozilla::dom;

already_AddRefed<PointerEvent>
NS_NewDOMPointerEvent(EventTarget* aOwner,
                      nsPresContext* aPresContext,
                      WidgetMouseEvent* aEvent)
{
  RefPtr<PointerEvent> it = new PointerEvent(aOwner, aPresContext, aEvent);
  return it.forget();
}
