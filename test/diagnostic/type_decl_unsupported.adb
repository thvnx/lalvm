-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- Diagnose unsupported types even when they are unused.

-- CHECK: type_decl_unsupported.adb:[[#@LINE+3]]:4: error: unsupported type declaration

procedure Type_Decl_Unsupported is
   type R is record
      A : Integer;
   end record;
begin
   null;
end Type_Decl_Unsupported;
