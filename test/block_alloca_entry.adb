-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm -O0 --emit=llvm %s | %FileCheck %s

-- CHECK-LABEL: define void @_ada_block_alloca_entry()
-- CHECK-NEXT: %[[X:.*]] = alloca i32
-- CHECK: %[[I:.*]] = phi i32
-- CHECK: store i32 %[[I]], ptr %[[X]]

procedure Block_Alloca_Entry is
begin
   for I in 1 .. 10 loop
      declare
         X : Integer := I;
      begin
         null;
      end;
   end loop;
end Block_Alloca_Entry;
