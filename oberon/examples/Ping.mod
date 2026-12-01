MODULE Ping;
(* Two jobs passing a token back and forth 2000 times through counting events,
   probably on different processors. This is the parent; it starts BIN/PONG.
   "pp.a" goes Ping -> Pong, "pp.b" goes Pong -> Ping, "pp.stop" ends Pong. *)
IMPORT Kernel, Out;

CONST N = 2000;

VAR a, b, stop, id, r, code, i, bad, t0: INTEGER;
    why: ARRAY 64 OF CHAR;

BEGIN
  a := Kernel.EventOpen("pp.a", Kernel.EventCreate + Kernel.EventCounting);
  b := Kernel.EventOpen("pp.b", Kernel.EventCreate + Kernel.EventCounting);
  stop := Kernel.EventOpen("pp.stop", Kernel.EventCreate);
  IF (a < 0) OR (b < 0) OR (stop < 0) THEN
    Out.String("cannot open the events"); Out.Ln; Kernel.Exit(1)
  END;
  r := Kernel.EventReset(stop);
  id := Kernel.Spawn("BIN/PONG", 0, why);
  IF id < 0 THEN
    Out.String("cannot start BIN/PONG: "); Out.String(why); Out.Ln;
    Kernel.Exit(1)
  END;
  t0 := Kernel.Ticks();
  bad := 0;
  FOR i := 1 TO N DO
    r := Kernel.EventCause(a);
    r := Kernel.EventWait(b, 2000);
    IF r # 0 THEN bad := bad + 1 END
  END;
  r := Kernel.EventCause(stop);
  r := Kernel.EventCause(a); (* wakes Pong so that it sees the stop *)
  r := Kernel.Wait(id, code);
  Out.String("ping: "); Out.Int(N, 0); Out.String(" round trips in ");
  Out.Int(Kernel.Ticks() - t0, 0); Out.String(" ticks; Pong handled ");
  Out.Int(code, 0); Out.String("; missed replies: "); Out.Int(bad, 0); Out.Ln;
  IF (bad = 0) & (code = N) THEN Out.String("PING OK") ELSE Out.String("PING FAILED") END;
  Out.Ln
END Ping.
