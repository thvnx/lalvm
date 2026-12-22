-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

procedure Derived_Enum_Unsupported is
   -- CHECK: derived_enum_unsupported.adb:[[#@LINE+1]]:4: error: derived enumeration types are not supported
   type Flag is new Boolean;
begin
   null;
end Derived_Enum_Unsupported;
