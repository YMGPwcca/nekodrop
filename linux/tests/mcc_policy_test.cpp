// SPDX-License-Identifier: MIT
#include "linux_mcc_policy.h"
#include <cstdlib>
#include <iostream>
using namespace neko::mcc;
static void check(bool ok, const char *why) {
  if (!ok) { std::cerr << why << '\n'; std::exit(1); }
}
int main() {
  check(profile_error(0,51,"VN")==0,"new complete profile");
  check(profile_error(1,51,"00")==0,"world profile query");
  check(profile_error(1,0,"00")==EPROTO,"empty same profile cannot authorize TX");
  check(profile_error(4,0,"00")==EACCES,"observed illegal empty reply");
  check(profile_error(4,51,"US")==EACCES,"illegal fallback is not accepted without query");
  for(unsigned s=2;s<=5;++s) check(may_refresh(profile_error(s,0,"00")),"refusal refresh only");
  for(unsigned s=6;s<=10;++s) check(profile_error(s,51,"VN")==EPROTO,"unexpected mode");
  check(!may_refresh(EIO)&&!may_refresh(EPROTO)&&!may_refresh(ETIMEDOUT),"transport/format failures are fatal");
  for(auto cc:{"ZZ","A","A1","vn","", "USA"}) check(profile_error(1,51,cc)==EPROTO,"invalid country");
  check(profile_error(1,257,"VN")==EPROTO,"oversize channel table");
  check(profile_size(24,24,0),"empty reply structurally valid");
  check(profile_size(228,24,51),"complete payload");
  check(!profile_size(227,24,51)&&!profile_size(23,24,0)&&!profile_size(24,24,UINT32_MAX),"malformed lengths");
  std::cout << "MCC reply validation policy PASS\n";
}
