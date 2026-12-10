-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- DEFINE: %{compile} = %lalvm --emit=mlir -g -P %S/imports.gpr
-- RUN: %{compile} %S/limits.ads -o %t.limits.mlir
-- RUN: %{compile} %S/settings.ads -o %t.settings.mlir
-- RUN: %{compile} %s -o %t.main.mlir
-- DEFINE: %{bind} = %lalvm --bind --emit=mlir %t.main.mlir --bind-input %t.settings.mlir
-- RUN: %{bind} --bind-input %t.limits.mlir | %FileCheck %s

-- RUN: %not %{bind} 2>&1 | %FileCheck %s --check-prefix=MISSING
-- RUN: %not %{bind} --bind-input %t.settings.mlir 2>&1 | %FileCheck %s --check-prefix=DUP

-- RUN: sed 's/spec = "[0-9a-f]*"/spec = "0000000000000000000000000000000000000000000000000000000000000000"/' %t.limits.mlir > %t.stale.mlir
-- RUN: %not %{bind} --bind-input %t.stale.mlir 2>&1 | %FileCheck %s --check-prefix=HASH

-- RUN: touch -t 200001010000 %t.settings.mlir
-- RUN: %not %{bind} --bind-input %t.limits.mlir 2>&1 | %FileCheck %s --check-prefix=TIME

-- CHECK: llvm.call @_ada_bind_compiled() : () -> i32
-- MISSING: settings.mlir: missing compiled module @limits
-- DUP: duplicate provider for @settings
-- HASH: settings.mlir: fingerprint mismatch for @limits
-- TIME: settings.mlir: imported module is newer: @limits

with Settings;

function Bind_Compiled return Integer is
begin
   return Settings.Count'First;
end Bind_Compiled;
