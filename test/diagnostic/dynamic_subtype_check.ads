-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- CHECK: error: range of dynamic subtype 'dynamic_subtype_check.s' is not available

package Dynamic_Subtype_Check is
   function Limit return Integer is (10);
   subtype S is Integer range 1 .. Limit;
   function F (X : Integer) return Integer is (S (X));
end Dynamic_Subtype_Check;
