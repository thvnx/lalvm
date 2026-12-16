-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: mkdir -p %t
-- RUN: echo "project Pkg is end Pkg;" > %t/pkg.gpr
-- RUN: echo "package Ext is type Vec is array (1 .. 4) of Integer; end Ext;" > %t/ext.ads
-- RUN: cp %s %t/imported_array.adb
-- RUN: %lalvm -P %t/pkg.gpr %t/imported_array.adb --emit=mlir | %FileCheck %s

-- CHECK-DAG: ada.type @ext.__anonymous_vec_index_1 subtype @standard.integer
-- CHECK-DAG: ada.type @ext.vec : !ada.array<i32[i32 x 4]> = #ada.array_info<component @standard.integer, dim @ext.__anonymous_vec_index_1
-- CHECK: ada.object : !ada.ref<!ada.qual<!ada.array<i32[i32 x 4]>, @ext.vec>>

with Ext;

procedure Imported_Array is
   V : Ext.Vec;
begin
   null;
end Imported_Array;
