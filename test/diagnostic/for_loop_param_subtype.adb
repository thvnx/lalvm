-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

procedure For_Loop_Param_Subtype is
begin
   -- CHECK: for_loop_param_subtype.adb:[[#@LINE+1]]:12: error: subtype indication not allowed in a loop parameter specification
   for I : Positive in 1 .. 3 loop
      null;
   end loop;
end For_Loop_Param_Subtype;
