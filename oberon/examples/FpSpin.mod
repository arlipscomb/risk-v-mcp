MODULE FpSpin;
(* Like Spin, but the work is floating point, and it checks itself: every round computes the
   same small piece of the Mandelbrot set and the answer must be the same every time, however
   many times the job was interrupted or moved to another processor in between. Exits with the
   number of rounds, or -1 if an answer was ever different. *)
IMPORT Kernel, Out;

VAR t0, t1, i, n, c0, c1, moved, bad, ref, got: INTEGER;

PROCEDURE Round(): INTEGER;
  VAR px, py, it, total: INTEGER; cr, ci, zr, zi, t: REAL;
BEGIN
  total := 0;
  FOR py := 0 TO 7 DO
    FOR px := 0 TO 15 DO
      cr := -2.0 + 2.5 * FLT(px) / 16.0;
      ci := -1.0 + 2.0 * FLT(py) / 8.0;
      zr := 0.0; zi := 0.0; it := 0;
      WHILE (it < 60) & (zr * zr + zi * zi <= 4.0) DO
        t := zr * zr - zi * zi + cr;
        zi := 2.0 * zr * zi + ci;
        zr := t;
        INC(it)
      END;
      total := total + it
    END
  END;
  RETURN total
END Round;

BEGIN
  t0 := Kernel.Ticks();
  c0 := Kernel.CpuId(); c1 := c0; moved := 0;
  ref := Round(); n := 0; bad := 0;
  REPEAT
    FOR i := 1 TO 20 DO
      got := Round();
      IF got # ref THEN INC(bad) END
    END;
    n := n + 20;
    t1 := Kernel.Ticks();
    IF Kernel.CpuId() # c1 THEN c1 := Kernel.CpuId(); moved := moved + 1 END
  UNTIL t1 - t0 >= 200;
  Out.String("job "); Out.Int(Kernel.GetId(), 0);
  Out.String(": "); Out.Int(n, 0); Out.String(" rounds, started on cpu "); Out.Int(c0, 0);
  Out.String(", moved "); Out.Int(moved, 0); Out.String(" times, ");
  IF bad = 0 THEN
    Out.String("no FP errors"); Out.Ln;
    Kernel.Exit(n)
  ELSE
    Out.String("FP ERRORS: "); Out.Int(bad, 0); Out.Ln;
    Kernel.Exit(-1)
  END
END FpSpin.
