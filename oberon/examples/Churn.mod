MODULE Churn;
(* Stress test for creating and ending jobs: 100 rounds of four BIN/NOP jobs
   started together, then waited for. With several processors the starts, exits
   and page allocations of different jobs overlap. Each job must end with code 7. *)
IMPORT Kernel, Out;

CONST Rounds = 100;

VAR ids: ARRAY 4 OF INTEGER;
    why: ARRAY 64 OF CHAR;
    round, i, r, code, started, problems, t0: INTEGER;

BEGIN
  t0 := Kernel.Ticks();
  started := 0;
  problems := 0;
  FOR round := 1 TO Rounds DO
    FOR i := 0 TO 3 DO
      ids[i] := Kernel.Spawn("BIN/NOP", 0, why);
      IF ids[i] < 0 THEN
        problems := problems + 1
      ELSE
        started := started + 1
      END
    END;
    FOR i := 0 TO 3 DO
      IF ids[i] >= 0 THEN
        r := Kernel.Wait(ids[i], code);
        IF (r # 0) OR (code # 7) THEN problems := problems + 1 END
      END
    END
  END;
  Out.String("started "); Out.Int(started, 0);
  Out.String(" jobs, problems: "); Out.Int(problems, 0);
  Out.String(", "); Out.Int(Kernel.Ticks() - t0, 0); Out.String(" ticks"); Out.Ln;
  IF problems = 0 THEN Out.String("CHURN OK") ELSE Out.String("CHURN FAILED") END;
  Out.Ln
END Churn.
