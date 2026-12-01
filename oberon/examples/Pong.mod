MODULE Pong;
(* The child of Ping: answers every token on "pp.a" with one on "pp.b" until
   "pp.stop" is caused. Ends with the number of tokens it answered. *)
IMPORT Kernel;

VAR a, b, stop, r, n: INTEGER; done: BOOLEAN;

BEGIN
  a := Kernel.EventOpen("pp.a", Kernel.EventCreate + Kernel.EventCounting);
  b := Kernel.EventOpen("pp.b", Kernel.EventCreate + Kernel.EventCounting);
  stop := Kernel.EventOpen("pp.stop", Kernel.EventCreate);
  n := 0;
  done := FALSE;
  WHILE ~done DO
    r := Kernel.EventWait(a, 500);
    IF Kernel.EventProbe(stop) = 1 THEN
      done := TRUE
    ELSIF r = 0 THEN
      n := n + 1;
      r := Kernel.EventCause(b)
    END
  END;
  Kernel.Exit(n)
END Pong.
