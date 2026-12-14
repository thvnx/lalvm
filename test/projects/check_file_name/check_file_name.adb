-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- RUN: %lalvm --emit=llvm -P %S/prj.gpr %s | %FileCheck %s

-- CHECK-DAG: @[[SPEC:lalvm\.file[0-9_]*]] = private constant {{.*}} c"check_file_name.ads\00"
-- CHECK-DAG: @[[BODY:lalvm\.file[0-9_]*]] = private constant {{.*}} c"check_file_name.adb\00"
-- CHECK-LABEL: define i32 @check_file_name__twice(
-- CHECK: call void @__lalvm_rcheck_CE_Overflow_Check(ptr @[[SPEC]], i32 5)
-- CHECK-LABEL: define i32 @check_file_name__increment(
-- CHECK-COUNT-2: call void @__lalvm_rcheck_CE_Overflow_Check(ptr @[[BODY]], i32 [[#@LINE+5]])

package body Check_File_Name is
   function Increment (X : Integer) return Integer is
   begin
      return X + 1 + 1;
   end Increment;
end Check_File_Name;
