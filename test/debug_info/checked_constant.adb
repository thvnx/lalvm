-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm -g --emit=llvm %s | %FileCheck %s --implicit-check-not='#dbg_value('

-- Only X and the result of the checked negation describe Ada objects.
-- CHECK: #dbg_value(i32 %{{[0-9]+}},
-- CHECK: %[[RESULT:[0-9]+]] = extractvalue { i32, i1 } %{{[0-9]+}}, 0
-- CHECK: #dbg_value(i32 %[[RESULT]], ![[VAR:[0-9]+]],
-- CHECK: ![[VAR]] = !DILocalVariable(name: "negated",

function Checked_Constant (X : Integer) return Integer is
   Negated : constant Integer := -X;
begin
   return Negated;
end Checked_Constant;
