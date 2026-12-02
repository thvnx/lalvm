-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm --emit=mlir %s 2>&1 | %FileCheck %s
-- CHECK: warning: file name does not match unit name, should be "spec_no_code-child.ads"
-- CHECK: module @spec_no_code.child

package Spec_No_Code.Child is
end Spec_No_Code.Child;
