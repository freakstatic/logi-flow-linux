// SPDX-License-Identifier: GPL-2.0-or-later
//
// stropts.h — minimal Linux shim for the Solaris STREAMS API that
// thekogans/stream/src/Socket.cpp expects.  None of the ioctl/putmsg
// primitives are actually called in Linux-only code paths; we just
// need the include to succeed.

#pragma once
