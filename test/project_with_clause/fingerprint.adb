-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- DEFINE: %{binder_record} = sed -n 's/^.*loc(fused<\(.*\)>\[.*$/\1/p'
-- RUN: mkdir -p %t/a %t/b
-- RUN: cp %s %S/engine.ads %S/engine.adb %S/config.ads %S/pkg.gpr %t/a
-- RUN: cp %t/a/* %t/b
-- RUN: %lalvm --emit=mlir -g -P %t/a/pkg.gpr %t/a/fingerprint.adb | %{binder_record} > %t/client
-- RUN: %lalvm --emit=mlir -g -P %t/a/pkg.gpr %t/a/engine.adb | %{binder_record} > %t/provider
-- RUN: cat %t/provider %t/client | %FileCheck %s
-- RUN: %lalvm --emit=mlir -g -P %t/b/pkg.gpr %t/b/engine.adb | %{binder_record} > %t/moved
-- RUN: diff %t/provider %t/moved
-- RUN: echo '-- body edit' >> %t/b/engine.adb
-- RUN: %lalvm --emit=mlir -g -P %t/b/pkg.gpr %t/b/fingerprint.adb | %{binder_record} > %t/changed
-- RUN: %lalvm --emit=mlir -g -P %t/b/pkg.gpr %t/b/engine.adb | %{binder_record} > %t/provider
-- RUN: cat %t/provider %t/changed | %FileCheck %s
-- RUN: diff %t/client %t/changed
-- RUN: %not diff %t/provider %t/moved
-- RUN: echo '-- spec edit' >> %t/b/engine.ads
-- RUN: %lalvm --emit=mlir -g -P %t/b/pkg.gpr %t/b/fingerprint.adb | %{binder_record} > %t/changed
-- RUN: %not diff %t/client %t/changed

-- CHECK: {ada.fingerprint = {body = "{{[0-9a-f]+}}", spec = "[[ENGINE:[0-9a-f]+]]"
-- CHECK: {ada.fingerprint
-- CHECK-SAME: #ada.unit_dependency<@engine, "[[ENGINE]]">

with Engine;
procedure Fingerprint is
begin
   null;
end Fingerprint;
