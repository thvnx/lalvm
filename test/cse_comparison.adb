-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm -O1 --emit=llvm --mlir-print-ir-after=cse %s -o /dev/null 2>&1 | %FileCheck %s

-- CHECK-LABEL: func.func @_ada_cse_comparison(
-- CHECK:       %[[CMP:.*]] = ada.cmp "<"
-- CHECK-NEXT:  return %[[CMP]], %[[CMP]] :

procedure Cse_Comparison (A, B : Integer; X, Y : out Boolean) is
begin
   X := A < B;
   Y := A < B;
end Cse_Comparison;
