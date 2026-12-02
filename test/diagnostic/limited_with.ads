-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir -P %S/../project_with_clause/pkg.gpr %s 2>&1 | %FileCheck %s
-- CHECK: limited_with.ads:[[# @LINE + 2]]:1: error: limited with clauses are not supported

limited with Config;
package Limited_With is
end Limited_With;
