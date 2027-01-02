// SPDX-License-Identifier: MIT

#include "AliasTypes.h"

class TestScalarAliasCoResident
{
  CoResidentScalarId _id;

  // NEGATIVE A scalar alias also requires its provider, not just its underlying type.
  void consume(CoResidentAliasOwner const& owner);
};
