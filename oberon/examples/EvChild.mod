MODULE EvChild;
(* The child of Events: takes items of work until it is told to stop. It waits
   for work at most half a second at a time, so it notices "demo.stop". *)
IMPORT Kernel, Out;

VAR ready, work, reply, stop, r, n: INTEGER; done: BOOLEAN;

BEGIN
  ready := Kernel.EventOpen("demo.ready", Kernel.EventCreate);
  work := Kernel.EventOpen("demo.work", Kernel.EventCreate + Kernel.EventCounting);
  reply := Kernel.EventOpen("demo.reply", Kernel.EventCreate + Kernel.EventCounting);
  stop := Kernel.EventOpen("demo.stop", Kernel.EventCreate);
  Out.String("child: started"); Out.Ln;
  r := Kernel.EventCause(ready);
  n := 0;
  done := FALSE;
  WHILE ~done DO
    r := Kernel.EventWait(work, 500);
    IF r = 0 THEN
      n := n + 1;
      Out.String("child: item "); Out.Int(n, 0); Out.Ln;
      r := Kernel.EventCause(reply)
    ELSIF Kernel.EventProbe(stop) = 1 THEN
      done := TRUE
    END
  END;
  Out.String("child: stopping"); Out.Ln;
  Kernel.Exit(n)
END EvChild.
