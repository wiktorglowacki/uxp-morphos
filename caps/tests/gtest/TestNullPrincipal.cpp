/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"
#include "mozilla/BasePrincipal.h"
#include "mozilla/ipc/BackgroundUtils.h"
#include "mozilla/ipc/PBackgroundSharedTypes.h"
#include "nsIURI.h"
#include "nsNetUtil.h"
#include "nsNullPrincipal.h"

using namespace mozilla;
using namespace mozilla::ipc;

TEST(NullPrincipal, BackgroundRoundTrip)
{
  PrincipalOriginAttributes attrs;
  attrs.mUserContextId = 7;
  attrs.mPrivateBrowsingId = 1;
  RefPtr<nsNullPrincipal> principal = nsNullPrincipal::Create(attrs);
  nsAutoCString original;
  ASSERT_EQ(NS_OK, principal->GetOrigin(original));

  PrincipalInfo info;
  ASSERT_EQ(NS_OK, PrincipalToPrincipalInfo(principal, &info));
  ASSERT_EQ(PrincipalInfo::TNullPrincipalInfo, info.type());
  EXPECT_EQ(attrs, info.get_NullPrincipalInfo().attrs());
  nsCOMPtr<nsIURI> uri;
  ASSERT_EQ(NS_OK, principal->GetURI(getter_AddRefs(uri)));
  nsAutoCString spec;
  ASSERT_EQ(NS_OK, uri->GetSpec(spec));
  EXPECT_TRUE(spec.Equals(info.get_NullPrincipalInfo().spec()));

  // Exercise the generated IPC payload and its copy, including the new URI.
  PrincipalInfo decoded(info);
  ASSERT_EQ(PrincipalInfo::TNullPrincipalInfo, decoded.type());
  EXPECT_TRUE(spec.Equals(decoded.get_NullPrincipalInfo().spec()));
  nsresult rv;
  nsCOMPtr<nsIPrincipal> restored = PrincipalInfoToPrincipal(decoded, &rv);
  ASSERT_EQ(NS_OK, rv);
  ASSERT_TRUE(restored);
  nsAutoCString origin;
  ASSERT_EQ(NS_OK, restored->GetOrigin(origin));
  EXPECT_TRUE(original.Equals(origin));
  EXPECT_EQ(attrs, BasePrincipal::Cast(restored)->OriginAttributesRef());

  // Preserving URI transport must not change pointer-only subsumption.
  EXPECT_TRUE(static_cast<nsIPrincipal*>(principal.get())->Subsumes(principal));
  EXPECT_FALSE(static_cast<nsIPrincipal*>(principal.get())->Subsumes(restored));
  EXPECT_FALSE(restored->Subsumes(principal));
}

TEST(NullPrincipal, DistinctGeneratedOrigins)
{
  RefPtr<nsNullPrincipal> first = nsNullPrincipal::Create();
  RefPtr<nsNullPrincipal> second = nsNullPrincipal::Create();
  nsAutoCString firstOrigin;
  nsAutoCString secondOrigin;
  ASSERT_EQ(NS_OK, first->GetOrigin(firstOrigin));
  ASSERT_EQ(NS_OK, second->GetOrigin(secondOrigin));
  EXPECT_FALSE(firstOrigin.Equals(secondOrigin));
  EXPECT_FALSE(static_cast<nsIPrincipal*>(first.get())->Subsumes(second));
}

TEST(NullPrincipal, RejectWrongScheme)
{
  PrincipalOriginAttributes attrs;
  nsCOMPtr<nsIURI> uri;
  ASSERT_EQ(NS_OK, NS_NewURI(getter_AddRefs(uri), "https://example.com/"));
  RefPtr<nsNullPrincipal> principal = new nsNullPrincipal();
  EXPECT_EQ(NS_ERROR_NOT_AVAILABLE, principal->Init(attrs, uri));

  PrincipalInfo info = NullPrincipalInfo(attrs, NS_LITERAL_CSTRING("https://example.com/"));
  nsresult rv;
  nsCOMPtr<nsIPrincipal> restored = PrincipalInfoToPrincipal(info, &rv);
  EXPECT_FALSE(restored);
  EXPECT_EQ(NS_ERROR_NOT_AVAILABLE, rv);
}
