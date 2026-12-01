MODULE Spin;
(* A job that does nothing but compute, for two seconds, and says how much it got
   done and where it ran. Run several at once (BIN/PAR does) to see whether the
   machine really runs them at the same time: with one processor each gets a
   share of the same work, with four each gets about as much as one alone. *)
IMPORT Kernel, Out;

VAR t0, t1, i, x, n, c0, c1, moved: INTEGER;

BEGIN
  t0 := Kernel.Ticks();
  c0 := Kernel.CpuId(); c1 := c0; moved := 0;
  x := 1; n := 0;
  REPEAT
    FOR i := 1 TO 4096 DO x := (x * 69069 + 1) MOD 4294967296 END;
    n := n + 1;
    t1 := Kernel.Ticks();
    IF Kernel.CpuId() # c1 THEN c1 := Kernel.CpuId(); moved := moved + 1 END
  UNTIL t1 - t0 >= 200;
  Out.String("job "); Out.Int(Kernel.GetId(), 0);
  Out.String(": "); Out.Int(n DIV 1000, 0); Out.String("."); Out.Int(n MOD 1000 DIV 100, 0);
  Out.String(" M loops; started on cpu "); Out.Int(c0, 0);
  Out.String(", moved "); Out.Int(moved, 0); Out.String(" times"); Out.Ln;
  Kernel.Exit(n)
END Spin.
