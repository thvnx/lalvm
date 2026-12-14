-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- CHECK: error: unsupported attribute 'max'

procedure Dynamic_Object_Bound (X : Integer) is
   Y : Integer range Integer'Max (X, 2) .. 10;
begin
   null;
end Dynamic_Object_Bound;
