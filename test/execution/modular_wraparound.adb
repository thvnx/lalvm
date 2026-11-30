-- SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
-- Copyright (c) 2026 The LALVM Project

-- REQUIRES: cc
-- RUN: %lalvm --emit=obj %s -o %t.o
-- RUN: %lalvm --bind %s -o %t.b.o
-- RUN: %cc %t.o %t.b.o %gnatstub -o %t
-- RUN: %t

function Modular_Wraparound return Integer is
   type M is mod 251;
   function Add (X, Y : M) return M
   is (X + Y);
   function Sub (X, Y : M) return M
   is (X - Y);
begin
   -- At 251 the sum needs reduction. At 256 the i8 addition also carries.
   if Add (249, 1) /= 250 or Add (250, 1) /= 0 or Add (250, 6) /= 5 then
      return 1;
   elsif Sub (250, 1) /= 249 or Sub (0, 1) /= 250 then
      return 2;
   end if;
   return 0;
end Modular_Wraparound;
