MODULE FpPar;
(* Starts four BIN/FPSPIN jobs at once and waits for them. With several processors (make run
   SMP=4) the jobs run, and are moved about, at the same time: the floating point registers
   of each must come through that unharmed. Prints FP OK, or how many jobs saw an error. *)
IMPORT Kernel, Out;

VAR ids: ARRAY 4 OF INTEGER;
    why: ARRAY 64 OF CHAR;
    i, r, code, total, errors: INTEGER;

BEGIN
  FOR i := 0 TO 3 DO
    ids[i] := Kernel.Spawn("BIN/FPSPIN", 0, why);
    IF ids[i] < 0 THEN
      Out.String("cannot start BIN/FPSPIN: "); Out.String(why); Out.Ln;
      Kernel.Exit(1)
    END
  END;
  total := 0; errors := 0;
  FOR i := 0 TO 3 DO
    r := Kernel.Wait(ids[i], code);
    IF code < 0 THEN INC(errors) ELSE total := total + code END
  END;
  IF errors = 0 THEN
    Out.String("FP OK: "); Out.Int(total, 0); Out.String(" rounds in all"); Out.Ln
  ELSE
    Out.String("FP ERRORS in "); Out.Int(errors, 0); Out.String(" of 4 jobs"); Out.Ln
  END
END FpPar.
