-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- An object of an anonymous array type is diagnosed once at the object.

-- CHECK-NOT: failed to get type name
-- CHECK: error: array type used before its declaration
-- CHECK-NOT: error:

procedure Anonymous_Array_Object is
   X : array (1 .. 3) of Integer;
begin
   null;
end Anonymous_Array_Object;
