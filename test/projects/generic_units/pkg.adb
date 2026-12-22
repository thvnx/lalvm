-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir -P %S/prj.gpr %s 2>&1 | %FileCheck %s

-- CHECK: pkg.adb:[[#@LINE+1]]:1: error: generic units are not supported
package body Pkg is
   procedure Run is null;
end Pkg;
