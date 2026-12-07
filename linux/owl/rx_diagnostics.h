/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* No frame content, peer addresses or names are stored. The counters retain
 * only protocol metadata and the result of the actual OWL parser. */
struct rx_diagnostics {
  unsigned total, bad_envelope, no_buffer, outside_result;
  unsigned result[10]; /* OWL RX_RESULT values -3 through 6 */
  unsigned version[256], subtype[256], tlv_error[256];
  unsigned header_version_mismatch, error_without_tlv;
  int min_rssi, max_rssi, last_tlv;
  unsigned last_tlv_len;
  unsigned first_tlv_error_len[256];
};

static inline void rx_diag_init(struct rx_diagnostics *d) {
  memset(d,0,sizeof(*d)); d->min_rssi=127; d->max_rssi=-128; d->last_tlv=-1;
}
static inline int rx_diag_begin(struct rx_diagnostics *d,const uint8_t *p,size_t n,uint8_t expected_version) {
  ++d->total; d->last_tlv=-1; d->last_tlv_len=0;
  if (!p || n<50 || n>2314 || p[0] || p[1] || p[2]!=10 || p[3] ||
      p[4]!=0x22 || p[5] || p[6] || p[7] || p[8] || p[10]!=0xd0) {
    ++d->bad_envelope; return 0;
  }
  const int rssi=p[9]<128 ? (int)p[9] : (int)p[9]-256;
  if (rssi<d->min_rssi) d->min_rssi=rssi;
  if (rssi>d->max_rssi) d->max_rssi=rssi;
  ++d->version[p[39]];
  ++d->subtype[p[40]];
  if (p[39]!=expected_version) ++d->header_version_mismatch;
  return 1;
}
static inline void rx_diag_tlv(struct rx_diagnostics *d,uint8_t type,unsigned len) {
  d->last_tlv=type; d->last_tlv_len=len;
}
static inline void rx_diag_result(struct rx_diagnostics *d,int r) {
  if (r>=-3 && r<=6) ++d->result[r+3];
  else ++d->outside_result;
  if (r<0) {
    if (d->last_tlv<0) ++d->error_without_tlv;
    else {
      unsigned t=(unsigned)d->last_tlv;
      if (!d->tlv_error[t]) d->first_tlv_error_len[t]=d->last_tlv_len;
      ++d->tlv_error[t];
    }
  }
}
static inline void rx_diag_print(const struct rx_diagnostics *d,FILE *out) {
  static const char *const labels[]={"UNEXPECTED_VALUE_OR_TOO_SHORT","UNEXPECTED_TYPE","UNEXPECTED_FORMAT","OK","IGNORE","IGNORE_FROM_SELF","IGNORE_NOPROMISC","IGNORE_FAILED_CRC","IGNORE_RSSI","IGNORE_PEER"};
  fprintf(out,"OWL RX diagnostic: total=%u envelope-errors=%u allocation-errors=%u other-results=%u\n",d->total,d->bad_envelope,d->no_buffer,d->outside_result);
  if(d->min_rssi<=d->max_rssi) fprintf(out,"OWL RX signal: min=%d max=%d dBm; header-version-mismatch=%u\n",d->min_rssi,d->max_rssi,d->header_version_mismatch);
  for(unsigned i=0;i<10;++i) if(d->result[i]) fprintf(out,"OWL RX result %s (%d): %u\n",labels[i],(int)i-3,d->result[i]);
  for(unsigned i=0;i<256;++i) {
    if(d->version[i]) fprintf(out,"OWL RX action header version 0x%02x: %u\n",i,d->version[i]);
    if(d->subtype[i]) fprintf(out,"OWL RX action subtype %u: %u\n",i,d->subtype[i]);
    if(d->tlv_error[i]) fprintf(out,"OWL RX last TLV before error: type=%u first-length=%u count=%u\n",i,d->first_tlv_error_len[i],d->tlv_error[i]);
  }
  if(d->error_without_tlv) fprintf(out,"OWL RX errors before any TLV callback: %u\n",d->error_without_tlv);
}
