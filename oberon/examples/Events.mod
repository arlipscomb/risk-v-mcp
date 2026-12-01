MODULE Events;
(* Two jobs working together through events. This is the parent: it starts
   BIN/EVCHILD, hands it three items of work, collects three replies, then tells
   it to stop. "demo.work" and "demo.reply" are counting events (semaphores);
   "demo.ready" and "demo.stop" are normal ones: once caused they stay caused. *)
IMPORT Kernel, Out;

VAR ready, work, reply, stop, id, r, code, i: INTEGER;
    why: ARRAY 64 OF CHAR;

PROCEDURE Fail(msg: ARRAY OF CHAR; e: INTEGER);
BEGIN
  Out.String(msg); Out.String(": error "); Out.Int(e, 0); Out.Ln;
  Kernel.Exit(1)
END Fail;

BEGIN
  ready := Kernel.EventOpen("demo.ready", Kernel.EventCreate);
  work := Kernel.EventOpen("demo.work", Kernel.EventCreate + Kernel.EventCounting);
  reply := Kernel.EventOpen("demo.reply", Kernel.EventCreate + Kernel.EventCounting);
  stop := Kernel.EventOpen("demo.stop", Kernel.EventCreate);
  IF (ready < 0) OR (work < 0) OR (reply < 0) OR (stop < 0) THEN
    Fail("cannot open the events", ready + work + reply + stop)
  END;
  r := Kernel.EventReset(stop);

  id := Kernel.Spawn("BIN/EVCHILD", 0, why);
  IF id < 0 THEN
    Out.String("cannot start BIN/EVCHILD: "); Out.String(why); Out.Ln;
    Kernel.Exit(1)
  END;

  r := Kernel.EventWait(ready, 2000);
  IF r # 0 THEN Fail("the child never became ready", r) END;
  Out.String("parent: the child is ready; sending 3 items"); Out.Ln;
  FOR i := 1 TO 3 DO r := Kernel.EventCause(work) END;
  FOR i := 1 TO 3 DO
    r := Kernel.EventWait(reply, Kernel.EventForever);
    Out.String("parent: got reply "); Out.Int(i, 0); Out.Ln
  END;

  r := Kernel.EventCause(stop);
  r := Kernel.Wait(id, code);
  Out.String("parent: the child ended, having handled "); Out.Int(code, 0);
  Out.String(" items"); Out.Ln
END Events.
