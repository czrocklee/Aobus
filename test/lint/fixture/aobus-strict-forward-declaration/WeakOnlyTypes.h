// SPDX-License-Identifier: MIT

// Types that should ONLY be used via pointer/reference in the test.
// This header intentionally contains NO types used by-value or as base classes,
// so the checker CAN suggest forward-declaring these.
#pragma once

class TargetBadUniquePtr
{};
class TargetBadSharedPtr
{};
class TargetBadRefPtr
{};
class TargetBadRawPtr
{};
class TargetBadRef
{};
class TargetBadMacroPtr
{};

class ExtraTargetA
{};
