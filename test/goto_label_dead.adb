-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm --emit=mlir %s 2>&1 | %FileCheck %s
-- RUN: %lalvm -g --emit=llvm %s | %FileCheck %s --check-prefix=DBG

-- Only Live is reachable from the entry block.
-- CHECK: goto_label_dead.adb:[[#@LINE+14]]:4: warning: unreachable code
-- CHECK-NEXT: goto_label_dead.adb:[[#@LINE+18]]:4: warning: unreachable code
-- CHECK-NOT: warning:
-- CHECK: cf.br ^bb1
-- CHECK-NEXT: ^bb1:
-- CHECK-NEXT: ada.return
-- CHECK-NEXT: }
-- DBG-NOT: DILabel(
-- DBG: DILabel({{.*}}name: "live"
-- DBG-NOT: DILabel(

procedure Goto_Label_Dead (X : in out Integer) is
begin
   goto Live;
   <<Dead>>
   X := 1;
   goto Dead;
   <<Live>>
   return;
   <<Done>>
   X := 2;
end Goto_Label_Dead;
