-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm -b --emit=mlir -P %S/pkg.gpr %s | %lalvm -x mlir --emit=mlir -b - | %FileCheck %s
-- RUN: %lalvm --emit=mlir -g -P %S/pkg.gpr %s | %FileCheck %s --check-prefix=DEBUG
-- DEBUG: module @engine
-- DEBUG: #ada.unit<
-- CHECK: module @engine
-- CHECK: loc(fused<#ada.unit<spec = [@config], body = []>

package body Engine is
   procedure Run is
   begin
      null;
   end Run;
end Engine;
