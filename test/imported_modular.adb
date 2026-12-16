-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: mkdir -p %t
-- RUN: echo "project Pkg is end Pkg;" > %t/pkg.gpr
-- RUN: echo "package Ext is type Byte is mod 256; end Ext;" > %t/ext.ads
-- RUN: cp %s %t/imported_modular.adb
-- RUN: %lalvm -P %t/pkg.gpr %t/imported_modular.adb --emit=mlir | %FileCheck %s

-- CHECK: ada.type @ext.byte : i8 = #ada.int_info<mod 256>
-- CHECK: ada.convert explicit {{.*}} to !ada.qual<i8, @ext.byte>

with Ext;

function Imported_Modular (X : Integer) return Integer is
begin
   return Integer (Ext.Byte (X));
end Imported_Modular;
