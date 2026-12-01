MODULE Par;
(* Starts four BIN/SPIN jobs at once, waits for them and adds up the work they did.
   Compare the total with 1 processor (make run) and with 4 (make run SMP=4). *)
IMPORT Kernel, Out;

VAR ids: ARRAY 4 OF INTEGER;
    why: ARRAY 64 OF CHAR;
    i, r, code, total, t0: INTEGER;

BEGIN
  t0 := Kernel.Ticks();
  FOR i := 0 TO 3 DO
    ids[i] := Kernel.Spawn("BIN/SPIN", 0, why);
    IF ids[i] < 0 THEN
      Out.String("cannot start BIN/SPIN: "); Out.String(why); Out.Ln;
      Kernel.Exit(1)
    END
  END;
  total := 0;
  FOR i := 0 TO 3 DO
    r := Kernel.Wait(ids[i], code);
    total := total + code
  END;
  Out.String("four jobs, "); Out.Int(Kernel.Ticks() - t0, 0); Out.String(" ticks, ");
  Out.Int(total DIV 1000, 0); Out.String("."); Out.Int(total MOD 1000 DIV 100, 0);
  Out.String(" M loops in all"); Out.Ln
END Par.
