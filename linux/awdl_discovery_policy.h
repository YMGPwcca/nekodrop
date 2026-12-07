/* SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

/* Explicit supported social channels only. A 5 GHz selection does not
 * authorize RF transmission; the radio must also pass firmware LAR. */
static inline unsigned neko_channel(const char *s) {
  if (!s || !strcmp(s,"6")) return 6;
  if (!strcmp(s,"44")) return 44;
  if (!strcmp(s,"149")) return 149;
  return 0;
}
static inline unsigned neko_bt_coex(const char *s) {
  if (!s || !strcmp(s,"3")) return 3;
  if (!strcmp(s,"1")) return 1;
  if (!strcmp(s,"2")) return 2;
  return 0;
}
static inline int neko_channel_valid(uint32_t flags) { return (flags&1u)!=0; }
static inline int neko_channel_active(uint32_t flags) { return (flags&9u)==9u; }
/* Use the 20 MHz global operating class for the selected primary channel. */
static inline unsigned neko_opclass(unsigned ch) {
  return ch==6?81:ch==44?115:ch==149?124:0;
}
