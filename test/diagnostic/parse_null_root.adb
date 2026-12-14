-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %not %lalvm --emit=mlir %s 2>&1 | %FileCheck %s
-- RUN: %not %lalvm --emit=ast %s 2>&1 | %FileCheck %s

-- Libadalang reports a syntax error without producing a root node.

-- CHECK: parse_null_root.adb:12:1: error: Expected 'package', got Termination

with Config
