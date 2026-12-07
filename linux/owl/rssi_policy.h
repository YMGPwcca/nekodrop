/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <errno.h>
#include <stdlib.h>

/* Probe-only adjustment: keep OWL's RSSI filtering enabled. */
#define NEKO_RSSI_MIN (-90)
#define NEKO_RSSI_MAX (-65)
static inline int neko_rssi_parse(const char *text, signed char *out) {
  if (!text || !out || text[0]!='-' || text[1]<'0' || text[1]>'9') return 0;
  char *end=NULL;
  errno=0;
  const long value=strtol(text,&end,10);
  if (errno || *end || value<NEKO_RSSI_MIN || value>NEKO_RSSI_MAX) return 0;
  *out=(signed char)value;
  return 1;
}
