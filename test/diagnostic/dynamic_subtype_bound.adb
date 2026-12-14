-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- The bound must be evaluated even when S is unused.
-- CHECK: error: unsupported attribute 'max'

procedure Dynamic_Subtype_Bound (X : Integer) is
   subtype S is Integer range 1 .. Integer'Max (X, 2);
begin
   null;
end Dynamic_Subtype_Bound;
