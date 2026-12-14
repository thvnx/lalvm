-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s
-- RUN: %not %lalvm --emit=ast %s 2>&1 | %FileCheck %s
-- RUN: printf '' > %t.adb
-- RUN: %not %lalvm --emit=mlir %t.adb 2>&1 | %FileCheck %s --check-prefix=EMPTY

-- CHECK: empty_file.adb:1:1: error: compilation unit expected
-- EMPTY: .adb:1:1: error: compilation unit expected
