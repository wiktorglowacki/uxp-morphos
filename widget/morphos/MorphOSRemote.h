/* -*- Mode: C++; tab-width: 2; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef MorphOSRemote_h__
#define MorphOSRemote_h__

#include <stdint.h>
#ifndef EXEC_PORTS_H
#include <exec/ports.h>
#endif

#define MORPHOS_REMOTE_PORT_NAME "BLUEFOX.REMOTE"
#define MORPHOS_AREXX_PORT_NAME  "BLUEFOX.1"

#define MORPHOS_REMOTE_MAGIC          0x4246524Du /* 'BFRM' */
#define MORPHOS_REMOTE_FLAG_NEWWINDOW 1u
#define MORPHOS_REMOTE_FLAG_NEWTAB    2u
#define MORPHOS_REMOTE_FLAG_SHOW      4u
#define MORPHOS_REMOTE_FLAG_QUIT      8u

struct MorphOSRemoteMsg
{
  struct Message msg;
  uint32_t magic;
  uint32_t flags;
  uint32_t accepted;
  char url[2048];
};

#endif /* MorphOSRemote_h__ */
