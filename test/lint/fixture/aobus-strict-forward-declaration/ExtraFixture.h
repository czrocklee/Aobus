// SPDX-License-Identifier: MIT

#include "StrongTypes.h"
#include "WeakOnlyTypes.h"

#include <memory>

class ExtraBadParam
{
  // POSITIVE
  void test(ExtraTargetA* a);
};

class ExtraGoodParam
{
  ExtraTargetB* b;

public:
  // NEGATIVE
  void test() { b->doSomething(); }
};

class ExtraGoodReturnVal
{
  // NEGATIVE
  ExtraTargetC test();
};
