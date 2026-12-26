-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- Libadalang 27 cannot evaluate `7 mod 4` even though it is static (RM 4.9).

-- CHECK: array_bound_unsupported.adb:[[#@LINE+3]]:26: error: failed to evaluate array bound

procedure Array_Bound_Unsupported is
   type A is array (1 .. 7 mod 4) of Integer;
begin
   null;
end Array_Bound_Unsupported;
