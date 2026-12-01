MODULE EvDead;
(* Waits for an event that no job will ever cause. The kernel notices that
   nothing could wake this job and stops it, instead of hanging. *)
IMPORT Kernel, Out;

VAR e, r: INTEGER;

BEGIN
  e := Kernel.EventOpen("demo.never", Kernel.EventCreate);
  Out.String("waiting for an event nobody will cause..."); Out.Ln;
  r := Kernel.EventWait(e, Kernel.EventForever);
  Out.String("not reached"); Out.Ln
END EvDead.
