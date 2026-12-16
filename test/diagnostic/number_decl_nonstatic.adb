-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- CHECK: number_decl_nonstatic.adb:[[#@LINE+5]]:20: error: expression in number declaration is not static
-- CHECK-NEXT: number_decl_nonstatic.adb:[[#@LINE+4]]:20: note: "N" does not denote a static constant or a named number (RM 4.9(5))

procedure Number_Decl_Nonstatic is
   N : Integer := 10;
   M : constant := N;
begin
   null;
end Number_Decl_Nonstatic;
