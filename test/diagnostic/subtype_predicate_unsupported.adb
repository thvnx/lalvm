-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

procedure Subtype_Predicate_Unsupported is
   -- CHECK: subtype_predicate_unsupported.adb:[[#@LINE+2]]:11: error: subtype predicates are not supported
   subtype Small is Integer range 1 .. 10
     with Static_Predicate => Small in 1 | 3 | 5;
begin
   null;
end Subtype_Predicate_Unsupported;
