MODULE Nop;
(* Does nothing and ends with code 7. Churn starts it over and over. *)
IMPORT Kernel;
BEGIN
  Kernel.Exit(7)
END Nop.
