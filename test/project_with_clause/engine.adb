-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm -g --emit=mlir -P %S/pkg.gpr %s | %lalvm -x mlir --emit=mlir -g - | %FileCheck %s
-- RUN: %lalvm --emit=mlir -P %S/pkg.gpr %s | %FileCheck %s --check-prefix=PLAIN
-- PLAIN: module @engine
-- PLAIN-NOT: ada.unit
-- PLAIN-NOT: ada.fingerprint
-- CHECK: module @engine
-- CHECK: ada.unit = #ada.unit<spec = [#ada.unit_dependency<@config, "{{[0-9a-f]+}}">], body = []>

package body Engine is
   procedure Run is
   begin
      null;
   end Run;
end Engine;
