-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s

-- A write to Y must update X (RM 8.5.1).

-- CHECK: object_renaming_unsupported.adb:[[#@LINE+4]]:4: error: object renamings are not supported

procedure Object_Renaming_Unsupported is
   X : Integer := 3;
   Y : Integer renames X;
begin
   Y := 4;
end Object_Renaming_Unsupported;
