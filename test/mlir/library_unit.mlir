// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2026 The LALVM Project

// RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s
// CHECK: error: duplicate dependency @types

module @bad attributes {ada.unit = #ada.unit<spec = [#ada.unit_dependency<@types, "abc">, #ada.unit_dependency<@types, "abc", elaborate>]>} {}
